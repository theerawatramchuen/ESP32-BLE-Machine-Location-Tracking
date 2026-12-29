"""LiPo state-of-charge and days-remaining estimates.

The voltage->SoC table is an ASSUMPTION for a 1-cell LiPo under light load; calibrate it
with the Phase 1 discharge curve of the chosen cell (handoff §9, §12 item 5).
"""
from __future__ import annotations

import math
from datetime import datetime

# (loaded mV, % usable charge). 0 % = LDO cut-off region (~3.45 V).
SOC_TABLE = [
    (4150, 100), (4050, 90), (3970, 80), (3920, 70), (3870, 60), (3830, 50),
    (3790, 40), (3750, 30), (3710, 20), (3650, 10), (3550, 5), (3450, 0),
]


def mv_to_pct(mv: int | float | None) -> float | None:
    if mv is None or mv <= 0:
        return None
    if mv >= SOC_TABLE[0][0]:
        return 100.0
    if mv <= SOC_TABLE[-1][0]:
        return 0.0
    for (v_hi, p_hi), (v_lo, p_lo) in zip(SOC_TABLE, SOC_TABLE[1:]):
        if v_lo <= mv <= v_hi:
            return p_lo + (p_hi - p_lo) * (mv - v_lo) / (v_hi - v_lo)
    return None


def model_avg_current_ua(interval_s: int, sleep_ua: float, wake_mc: float) -> float:
    """I_avg = I_sleep + Q_wake / T   (µA = µA + mC*1000 / s)."""
    return sleep_ua + wake_mc * 1000.0 / max(1, interval_s)


def model_days_remaining(pct: float, capacity_mah: int, interval_s: int, sleep_ua: float,
                         wake_mc: float, self_discharge_pct_month: float, usable_fraction: float) -> float:
    """Solves dQ/dt = -I - k*Q (constant load + self-discharge proportional to remaining
    charge, handoff §9.1):  t = ln(1 + k*Q0/I) / k   [days]."""
    q0 = capacity_mah * usable_fraction * pct / 100.0
    i_day = model_avg_current_ua(interval_s, sleep_ua, wake_mc) * 24.0 / 1000.0   # mAh/day
    k = self_discharge_pct_month / 100.0 / 30.4                                    # 1/day
    if q0 <= 0:
        return 0.0
    if k <= 0:
        return q0 / i_day
    return math.log1p(k * q0 / i_day) / k


def trend_days_remaining(points: list[tuple[datetime, float]], min_span_days: float = 7.0,
                         min_points: int = 20) -> float | None:
    """Least-squares slope of SoC % vs time. Returns None if not enough evidence."""
    if len(points) < min_points:
        return None
    t0 = points[0][0]
    xs = [(t - t0).total_seconds() / 86400.0 for t, _ in points]
    if xs[-1] - xs[0] < min_span_days:
        return None
    ys = [p for _, p in points]
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return None
    slope = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx      # % per day
    if slope >= -0.005:
        return None                       # flat / charging / noise: fall back to model
    current = my + slope * (xs[-1] - mx)
    return max(0.0, current / -slope)


def estimate(mv: int | None, points: list[tuple[datetime, float]], capacity_mah: int, interval_s: int,
             sleep_ua: float, wake_mc: float, self_discharge: float, usable: float) -> tuple[float | None, float | None, str]:
    """Returns (pct, days_remaining, method)."""
    pct = mv_to_pct(mv)
    if pct is None:
        return None, None, "none"
    trend = trend_days_remaining(points)
    if trend is not None:
        return pct, trend, "trend"
    return pct, model_days_remaining(pct, capacity_mah, interval_s, sleep_ua, wake_mc,
                                     self_discharge, usable), "model"
