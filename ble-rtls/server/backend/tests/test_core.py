"""Unit tests for pure backend logic.  Run:  cd server/backend && python -m unittest -v"""
import unittest
from datetime import datetime, timedelta, timezone

from app import battery, payload
from app.config import Settings
from app.ingest import TagInfo, process_tags_message
from app.location import (GATEWAY_FAULT, KNOWN, MISSING, MOVING, UNCERTAIN, Obs, Params, TagLoc,
                          confidence, step, zone_scores)

NOW = datetime(2026, 12, 29, 3, 0, tzinfo=timezone.utc)
KEY = bytes(range(16))
GW_ZONE = {"g1": "Z1", "g2": "Z2", "g3": "Z3", "g4": "Z1"}
ZONE_FLOOR = {"Z1": "F1", "Z2": "F1", "Z3": "F1"}


def obs(**rssi):
    return [Obs(g, v, 6, 3, NOW) for g, v in rssi.items()]


class PayloadTests(unittest.TestCase):
    def test_roundtrip(self):
        adv = payload.build_adv(KEY, 0xFFFF, 0x0A1B2C3D, 77, 3870, payload.FLAG_COLD_BOOT)
        self.assertEqual(len(adv), 24)
        self.assertEqual(adv[:5], bytes([2, 1, 4, 20, 0xFF]))
        self.assertTrue(payload.verify_mac(KEY, 0xFFFF, 1, 0x0A1B2C3D, 77, adv[18], adv[19], adv[20:].hex()))
        self.assertFalse(payload.verify_mac(KEY, 0xFFFF, 1, 0x0A1B2C3D, 78, adv[18], adv[19], adv[20:].hex()))
        self.assertFalse(payload.verify_mac(KEY, 0xFFFF, 1, 0x0A1B2C3D, 77, adv[18], adv[19], "zz"))
        self.assertEqual(payload.batt_decode(adv[18]), 3870)
        self.assertIsNone(payload.batt_decode(0))


class LocationTests(unittest.TestCase):
    p = Params(confirm_windows=3)

    def test_scores_weighted_vs_strongest(self):
        o = obs(g1=-70, g4=-70, g2=-68)
        w = zone_scores(o, GW_ZONE, self.p)
        self.assertEqual(w[0][0], "Z1")                      # two gateways at -70 sum to -67 dB
        self.assertAlmostEqual(w[0][1], -66.99, places=1)
        s = zone_scores(o, GW_ZONE, Params(method="strongest"))
        self.assertEqual(s[0][0], "Z2")

    def test_floor_and_unknown_gateways_ignored(self):
        o = obs(g1=-99, gX=-40, g2=-80)
        self.assertEqual(zone_scores(o, GW_ZONE, self.p), [("Z2", -80.0)])

    def test_fingerprint(self):
        fps = {"Z1": {"g1": -60, "g2": -80}, "Z2": {"g1": -80, "g2": -60}}
        r = zone_scores(obs(g1=-79, g2=-62), GW_ZONE, Params(method="fingerprint"), fps)
        self.assertEqual(r[0][0], "Z2")

    def test_initial_fix_and_stable(self):
        s, ev = step(TagLoc("t"), obs(g1=-60, g2=-75, g3=-80), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        self.assertEqual((s.zone_id, s.state, ev.event_type), ("Z1", KNOWN, "INITIAL"))
        self.assertEqual(s.floor_id, "F1")
        s2, ev2 = step(s, obs(g1=-61, g2=-74, g3=-82), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        self.assertIsNone(ev2)
        self.assertEqual(s2.state, KNOWN)

    def test_relocation_needs_three_windows(self):
        s = TagLoc("t", zone_id="Z1", state=KNOWN)
        moved = obs(g1=-80, g2=-60, g3=-78)
        for i in range(2):
            s, ev = step(s, moved, GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
            self.assertIsNone(ev)
            self.assertEqual((s.state, s.zone_id, s.candidate_count), (MOVING, "Z1", i + 1))
        s, ev = step(s, moved, GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        self.assertEqual((ev.event_type, ev.from_zone, ev.to_zone), ("RELOCATED", "Z1", "Z2"))
        self.assertEqual((s.zone_id, s.state, s.candidate_count), ("Z2", KNOWN, 0))

    def test_single_reading_never_relocates(self):
        s = TagLoc("t", zone_id="Z1", state=KNOWN)
        s, _ = step(s, obs(g1=-80, g2=-60), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        s, _ = step(s, obs(g1=-60, g2=-80), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())   # back -> reset
        self.assertEqual((s.candidate_count, s.state), (0, KNOWN))
        s, ev = step(s, [Obs("g2", -50, 1, 1, NOW)], GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        self.assertIsNone(ev)            # 1 packet < min_packets: ignored
        self.assertEqual(s.zone_id, "Z1")

    def test_hysteresis(self):
        s = TagLoc("t", zone_id="Z1", state=KNOWN)
        for _ in range(5):               # Z2 better by 3 dB only (< 4 dB hysteresis)
            s, ev = step(s, obs(g1=-70, g2=-67, g3=-90), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
            self.assertIsNone(ev)
        self.assertEqual(s.zone_id, "Z1")
        self.assertEqual(s.state, KNOWN)

    def test_uncertain(self):
        s, ev = step(TagLoc("t"), obs(g1=-70, g2=-71), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        self.assertEqual((s.state, s.zone_id, ev), (UNCERTAIN, None, None))
        s, ev = step(TagLoc("t"), obs(g1=-70), GW_ZONE, ZONE_FLOOR, NOW, self.p, NOW, set())
        self.assertEqual(s.state, UNCERTAIN)            # only one gateway

    def test_missing_and_gateway_fault(self):
        old = NOW - timedelta(minutes=40)
        s = TagLoc("t", zone_id="Z1", state=KNOWN, usual_gateways=["g1", "g4"], last_seen=old)
        m, _ = step(s, [], GW_ZONE, ZONE_FLOOR, NOW, self.p, old, set())
        self.assertEqual((m.state, m.zone_id), (MISSING, "Z1"))     # last known zone kept
        f, _ = step(s, [], GW_ZONE, ZONE_FLOOR, NOW, self.p, old, {"g1", "g4"})
        self.assertEqual(f.state, GATEWAY_FAULT)
        recent = NOW - timedelta(minutes=5)
        k, _ = step(s, [], GW_ZONE, ZONE_FLOOR, NOW, self.p, recent, set())
        self.assertEqual(k.state, KNOWN)

    def test_confidence_range(self):
        self.assertEqual(confidence(3, 10, 3, self.p), 100)
        self.assertEqual(confidence(0, 0, 0, self.p), 0)


class BatteryTests(unittest.TestCase):
    def test_soc(self):
        self.assertEqual(battery.mv_to_pct(4200), 100.0)
        self.assertEqual(battery.mv_to_pct(3400), 0.0)
        self.assertAlmostEqual(battery.mv_to_pct(3850), 55.0)

    def test_model_matches_handoff_table(self):
        # handoff §9.2: 2,000 mAh, 120 s, typical (8 mC) -> 76 µA, 2.0 years
        self.assertAlmostEqual(battery.model_avg_current_ua(120, 9, 8), 75.67, places=1)
        d = battery.model_days_remaining(100, 2000, 120, 9, 8, 2, 0.85)
        self.assertAlmostEqual(d / 365, 2.0, delta=0.1)
        # 300 s best (3 mC): 19 µA -> 5.2 years
        d = battery.model_days_remaining(100, 2000, 300, 9, 3, 2, 0.85)
        self.assertAlmostEqual(d / 365, 5.2, delta=0.15)

    def test_trend(self):
        pts = [(NOW + timedelta(days=i / 2), 80 - i * 0.25) for i in range(40)]   # -0.5 %/day
        d = battery.trend_days_remaining(pts)
        self.assertAlmostEqual(d, (80 - 39 * 0.25) / 0.5, delta=1)
        self.assertIsNone(battery.trend_days_remaining(pts[:5]))


class IngestTests(unittest.TestCase):
    s = Settings()

    def entry(self, ctr, key=KEY, tid=0x0A1B2C3D, fl=0, bat=187):
        mac = payload.compute_mac(key, 0xFFFF, 1, tid, ctr, bat, fl).hex()
        t1 = NOW.timestamp() * 1000 - 2000
        return {"id": f"{tid:08x}", "n": 3, "rmax": -60, "rmed": -63, "t0": t1 - 50, "t1": t1, "ctr": ctr,
                "bat": bat, "fl": fl, "ver": 1, "mac": mac}

    def msg(self, *entries, ts_ok=True, ts=None):
        return {"v": 1, "gw": "g1", "ts": ts or NOW.timestamp() * 1000, "ts_ok": ts_ok, "tags": list(entries)}

    def test_valid_counter_replay_tamper(self):
        tags = {"0a1b2c3d": TagInfo(key=KEY)}
        b = process_tags_message(self.msg(self.entry(100)), "g1", NOW, tags, self.s)
        self.assertEqual(len(b.samples), 1)
        self.assertEqual(len(b.battery), 1)
        self.assertEqual(b.battery[0][2], 3870)
        # same counter from another gateway 10 s later: accepted, no new battery row
        b = process_tags_message(self.msg(self.entry(100)), "g2", NOW + timedelta(seconds=10), tags, self.s)
        self.assertEqual((len(b.samples), len(b.battery), len(b.security)), (1, 0, 0))
        # same counter 5 min later: replay
        b = process_tags_message(self.msg(self.entry(100)), "g2", NOW + timedelta(minutes=5), tags, self.s)
        self.assertEqual((len(b.samples), b.security[0][0]), (0, "REPLAY"))
        # old counter: replay
        b = process_tags_message(self.msg(self.entry(50)), "g2", NOW, tags, self.s)
        self.assertEqual(b.security[0][0], "REPLAY")
        # wrong key: tamper
        b = process_tags_message(self.msg(self.entry(101, key=bytes(16))), "g2", NOW, tags, self.s)
        self.assertEqual((len(b.samples), b.security[0][0]), (0, "TAMPER"))

    def test_unknown_and_unprovisioned(self):
        b = process_tags_message(self.msg(self.entry(1, tid=0x11111111),
                                          self.entry(1, tid=0x22222222, fl=payload.FLAG_UNPROVISIONED)),
                                 "g1", NOW, {}, self.s)
        self.assertEqual(b.unknown["11111111"]["reason"], "UNREGISTERED")
        self.assertEqual(b.unknown["22222222"]["reason"], "UNPROVISIONED")
        self.assertEqual(b.samples, [])

    def test_clock_correction(self):
        tags = {"0a1b2c3d": TagInfo(key=KEY)}
        skewed = NOW.timestamp() * 1000 - 3_600_000            # gateway clock 1 h behind
        e = self.entry(5)
        e["t1"] = skewed - 2000
        b = process_tags_message(self.msg(e, ts=skewed, ts_ok=False), "g1", NOW, tags, self.s)
        self.assertAlmostEqual((NOW - b.samples[0][0]).total_seconds(), 2.0, delta=0.01)


if __name__ == "__main__":
    unittest.main()
