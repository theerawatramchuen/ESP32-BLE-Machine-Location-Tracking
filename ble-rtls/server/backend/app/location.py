"""Zone location engine – pure logic (handoff §6). No database access here.

Per tag and evaluation:
  1. obs = per-gateway median RSSI / packet count over the sliding window (default 5 min)
  2. zone scores by method: 'strongest' | 'weighted' | 'fingerprint'
  3. state machine: KNOWN / MOVING / UNCERTAIN / MISSING / GATEWAY_FAULT with
     relocation confirmed only after N consecutive winning windows and >= hysteresis dB.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field, replace
from datetime import datetime

KNOWN = "KNOWN"
MOVING = "MOVING"
UNCERTAIN = "UNCERTAIN"
MISSING = "MISSING"
GATEWAY_FAULT = "GATEWAY_FAULT"


@dataclass(frozen=True)
class Obs:
    gateway_id: str
    med_rssi: float
    packets: int
    reports: int          # distinct tag counters heard by this gateway
    last: datetime


@dataclass(frozen=True)
class Params:
    method: str = "weighted"
    window_s: int = 300
    confirm_windows: int = 3
    hysteresis_db: float = 4.0
    uncertain_margin_db: float = 3.0
    min_gateways: int = 2
    min_packets: int = 2
    rssi_floor: float = -95.0
    top_n: int = 4
    missing_after_s: int = 1560
    tag_interval_s: int = 120


@dataclass
class TagLoc:
    tag_id: str
    zone_id: str | None = None
    floor_id: str | None = None
    state: str = UNCERTAIN
    confidence: int = 0
    candidate_zone: str | None = None
    candidate_count: int = 0
    n_gateways: int = 0
    margin_db: float | None = None
    last_seen: datetime | None = None
    since: datetime | None = None            # time the current zone was confirmed
    usual_gateways: list[str] = field(default_factory=list)
    top: list[list] = field(default_factory=list)   # [[zone, score], ...] for the UI


@dataclass(frozen=True)
class Event:
    tag_id: str
    event_type: str          # INITIAL | RELOCATED
    from_zone: str | None
    to_zone: str
    confidence: int
    detail: dict


# ----------------------------------------------------------------------------- scoring

def _power_sum_db(values: list[float]) -> float:
    return 10.0 * math.log10(sum(10 ** (v / 10.0) for v in values))


def zone_scores(obs: list[Obs], gw_zone: dict[str, str], p: Params,
                fingerprints: dict[str, dict[str, float]] | None = None) -> list[tuple[str, float]]:
    """Returns [(zone_id, score_db)] sorted best first. Higher is better."""
    usable = [o for o in obs if o.gateway_id in gw_zone and o.med_rssi >= p.rssi_floor and o.packets > 0]
    if not usable:
        return []

    if p.method == "fingerprint" and fingerprints:
        heard = {o.gateway_id: o.med_rssi for o in usable}
        missing = p.rssi_floor - 5.0
        out = []
        for zone, fp in fingerprints.items():
            gws = set(fp) | set(heard)
            if not gws:
                continue
            d2 = sum((heard.get(g, missing) - fp.get(g, missing)) ** 2 for g in gws) / len(gws)
            out.append((zone, -math.sqrt(d2)))   # negative RMS distance in dB
        return sorted(out, key=lambda x: x[1], reverse=True)

    if p.method == "strongest":
        best: dict[str, float] = {}
        for o in usable:
            z = gw_zone[o.gateway_id]
            best[z] = max(best.get(z, -999.0), o.med_rssi)
        return sorted(best.items(), key=lambda x: x[1], reverse=True)

    # weighted (default): RSSI power sum of the top-N gateways, grouped by zone
    top = sorted(usable, key=lambda o: o.med_rssi, reverse=True)[: max(1, p.top_n)]
    per_zone: dict[str, list[float]] = {}
    for o in top:
        per_zone.setdefault(gw_zone[o.gateway_id], []).append(o.med_rssi)
    return sorted(((z, _power_sum_db(v)) for z, v in per_zone.items()), key=lambda x: x[1], reverse=True)


def confidence(n_gw: int, margin_db: float, reports: int, p: Params) -> int:
    """0..100 = 40 % gateway count (3+ = full) + 40 % margin (10 dB = full) + 20 % reports."""
    expected = max(1.0, p.window_s / max(1, p.tag_interval_s))
    gw_f = min(n_gw, 3) / 3.0
    m_f = min(max(margin_db, 0.0), 10.0) / 10.0
    r_f = min(reports / expected, 1.0)
    return int(round(100 * (0.4 * gw_f + 0.4 * m_f + 0.2 * r_f)))


# ----------------------------------------------------------------------------- state machine

def step(prev: TagLoc, obs: list[Obs], gw_zone: dict[str, str], zone_floor: dict[str, str],
         now: datetime, p: Params, last_seen: datetime | None, gateways_offline: set[str],
         fingerprints: dict[str, dict[str, float]] | None = None) -> tuple[TagLoc, Event | None]:
    s = replace(prev)
    s.usual_gateways = list(prev.usual_gateways)
    if last_seen is not None and (s.last_seen is None or last_seen > s.last_seen):
        s.last_seen = last_seen

    total_packets = sum(o.packets for o in obs)
    if total_packets < p.min_packets:
        # Not enough data in this window: never move, maybe flag MISSING / GATEWAY_FAULT
        if s.last_seen is None or (now - s.last_seen).total_seconds() >= p.missing_after_s:
            usual = [g for g in s.usual_gateways if g in gw_zone]
            if usual and all(g in gateways_offline for g in usual):
                s.state = GATEWAY_FAULT
            else:
                s.state = MISSING
            s.confidence = 0
            s.candidate_zone, s.candidate_count = None, 0
        return s, None

    scores = zone_scores(obs, gw_zone, p, fingerprints)
    usable_gw = [o for o in obs if o.gateway_id in gw_zone and o.med_rssi >= p.rssi_floor]
    n_gw = len(usable_gw)
    s.n_gateways = n_gw
    s.top = [[z, round(v, 1)] for z, v in scores[:3]]
    if not scores:
        s.state = UNCERTAIN
        s.confidence = 0
        return s, None

    winner, s1 = scores[0]
    s2 = scores[1][1] if len(scores) > 1 else (p.rssi_floor if p.method != "fingerprint" else s1 - 10.0)
    margin = s1 - s2
    reports = max((o.reports for o in obs), default=0)
    s.margin_db = round(margin, 1)
    s.confidence = confidence(n_gw, margin, reports, p)
    s.usual_gateways = [o.gateway_id for o in sorted(usable_gw, key=lambda o: o.med_rssi, reverse=True)[:3]]
    uncertain = n_gw < p.min_gateways or margin < p.uncertain_margin_db

    if s.zone_id is None:
        if uncertain:
            s.state = UNCERTAIN
            return s, None
        s.zone_id, s.floor_id, s.since = winner, zone_floor.get(winner), now
        s.state = KNOWN
        s.candidate_zone, s.candidate_count = None, 0
        return s, Event(s.tag_id, "INITIAL", None, winner, s.confidence,
                        {"scores": s.top, "n_gateways": n_gw})

    if winner == s.zone_id:
        s.state = UNCERTAIN if uncertain else KNOWN
        s.candidate_zone, s.candidate_count = None, 0
        return s, None

    current_score = dict(scores).get(s.zone_id, p.rssi_floor if p.method != "fingerprint" else s1 - 100.0)
    beats_current = (s1 - current_score) >= p.hysteresis_db and n_gw >= p.min_gateways
    if not beats_current:
        s.state = UNCERTAIN if uncertain else KNOWN
        s.candidate_zone, s.candidate_count = None, 0
        return s, None

    if s.candidate_zone == winner:
        s.candidate_count += 1
    else:
        s.candidate_zone, s.candidate_count = winner, 1

    if s.candidate_count >= p.confirm_windows:
        old = s.zone_id
        s.zone_id, s.floor_id, s.since = winner, zone_floor.get(winner), now
        s.state = UNCERTAIN if uncertain else KNOWN
        s.candidate_zone, s.candidate_count = None, 0
        return s, Event(s.tag_id, "RELOCATED", old, winner, s.confidence,
                        {"scores": s.top, "n_gateways": n_gw, "margin_db": s.margin_db,
                         "delta_vs_old_db": round(s1 - current_score, 1)})

    s.state = MOVING
    return s, None
