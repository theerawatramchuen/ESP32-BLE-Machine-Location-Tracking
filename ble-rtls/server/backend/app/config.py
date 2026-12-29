"""Runtime configuration from environment variables."""
from __future__ import annotations

import os
from dataclasses import dataclass, field


def _env(name: str, default: str) -> str:
    return os.environ.get(name, default)


def _int(name: str, default: int) -> int:
    return int(os.environ.get(name, default))


def _float(name: str, default: float) -> float:
    return float(os.environ.get(name, default))


@dataclass(frozen=True)
class Settings:
    database_url: str = field(default_factory=lambda: _env(
        "DATABASE_URL", "postgresql://rtls:rtls@localhost:5432/rtls"))

    # MQTT
    mqtt_host: str = field(default_factory=lambda: _env("MQTT_HOST", "localhost"))
    mqtt_port: int = field(default_factory=lambda: _int("MQTT_PORT", 8883))
    mqtt_ca: str = field(default_factory=lambda: _env("MQTT_CA", "/certs/ca.crt"))
    mqtt_cert: str = field(default_factory=lambda: _env("MQTT_CERT", "/certs/rtls-backend.crt"))
    mqtt_key: str = field(default_factory=lambda: _env("MQTT_KEY", "/certs/rtls-backend.key"))
    mqtt_tls: bool = field(default_factory=lambda: _env("MQTT_TLS", "1") == "1")
    site: str = field(default_factory=lambda: _env("SITE", "site1"))

    # Tag payload
    tag_company_id: int = field(default_factory=lambda: int(_env("TAG_COMPANY_ID", "0xFFFF"), 0))
    replay_grace_s: int = field(default_factory=lambda: _int("REPLAY_GRACE_S", 60))
    time_skew_tolerance_ms: int = field(default_factory=lambda: _int("TIME_SKEW_TOLERANCE_MS", 30000))
    battery_sample_period_s: int = field(default_factory=lambda: _int("BATTERY_SAMPLE_PERIOD_S", 900))

    # Location engine (handoff §6)
    loc_method: str = field(default_factory=lambda: _env("LOC_METHOD", "weighted"))
    loc_window_s: int = field(default_factory=lambda: _int("LOC_WINDOW_S", 300))
    loc_eval_period_s: int = field(default_factory=lambda: _int("LOC_EVAL_PERIOD_S", 120))
    loc_confirm_windows: int = field(default_factory=lambda: _int("LOC_CONFIRM_WINDOWS", 3))
    loc_hysteresis_db: float = field(default_factory=lambda: _float("LOC_HYSTERESIS_DB", 4.0))
    loc_uncertain_margin_db: float = field(default_factory=lambda: _float("LOC_UNCERTAIN_MARGIN_DB", 3.0))
    loc_min_gateways: int = field(default_factory=lambda: _int("LOC_MIN_GATEWAYS", 2))
    loc_min_packets: int = field(default_factory=lambda: _int("LOC_MIN_PACKETS", 2))
    loc_rssi_floor: float = field(default_factory=lambda: _float("LOC_RSSI_FLOOR", -95.0))
    loc_top_n: int = field(default_factory=lambda: _int("LOC_TOP_N", 4))

    # Alerts (handoff §7, §11)
    missing_after_s: int = field(default_factory=lambda: _int("MISSING_AFTER_S", 1560))
    gateway_offline_s: int = field(default_factory=lambda: _int("GATEWAY_OFFLINE_S", 180))
    low_batt_mv: int = field(default_factory=lambda: _int("LOW_BATT_MV", 3550))
    crit_batt_mv: int = field(default_factory=lambda: _int("CRIT_BATT_MV", 3450))
    low_batt_days: int = field(default_factory=lambda: _int("LOW_BATT_DAYS", 30))
    security_alert_autoclose_h: int = field(default_factory=lambda: _int("SECURITY_ALERT_AUTOCLOSE_H", 24))

    # Battery model (handoff §9.1 assumptions; replace with Phase 1 measurements)
    model_sleep_ua: float = field(default_factory=lambda: _float("MODEL_SLEEP_UA", 9.0))
    model_wake_mc: float = field(default_factory=lambda: _float("MODEL_WAKE_MC", 8.0))
    model_self_discharge_pct_month: float = field(
        default_factory=lambda: _float("MODEL_SELF_DISCHARGE_PCT_MONTH", 2.0))
    model_usable_fraction: float = field(default_factory=lambda: _float("MODEL_USABLE_FRACTION", 0.85))

    # API / auth
    auth_mode: str = field(default_factory=lambda: _env("AUTH_MODE", "none"))   # none|proxy|ldap
    auth_none_role: str = field(default_factory=lambda: _env("AUTH_NONE_ROLE", "maintenance"))
    admin_api_token: str = field(default_factory=lambda: _env("ADMIN_API_TOKEN", ""))
    secret_key: str = field(default_factory=lambda: _env("SECRET_KEY", ""))
    session_hours: int = field(default_factory=lambda: _int("SESSION_HOURS", 12))
    proxy_user_header: str = field(default_factory=lambda: _env("PROXY_USER_HEADER", "X-Forwarded-User"))
    proxy_groups_header: str = field(default_factory=lambda: _env("PROXY_GROUPS_HEADER", "X-Forwarded-Groups"))
    role_group_admin: str = field(default_factory=lambda: _env("ROLE_GROUP_ADMIN", "rtls-admin"))
    role_group_maintenance: str = field(default_factory=lambda: _env("ROLE_GROUP_MAINTENANCE", "rtls-maintenance"))
    role_group_viewer: str = field(default_factory=lambda: _env("ROLE_GROUP_VIEWER", "rtls-viewer"))
    ldap_url: str = field(default_factory=lambda: _env("LDAP_URL", "ldaps://ldap.example.local"))
    ldap_user_template: str = field(default_factory=lambda: _env("LDAP_USER_TEMPLATE", "{username}@example.local"))
    ldap_search_base: str = field(default_factory=lambda: _env("LDAP_SEARCH_BASE", "DC=example,DC=local"))
    ldap_user_filter: str = field(default_factory=lambda: _env(
        "LDAP_USER_FILTER", "(&(objectClass=user)(sAMAccountName={username}))"))
    plans_dir: str = field(default_factory=lambda: _env("PLANS_DIR", "/data/plans"))
    ui_refresh_s: int = field(default_factory=lambda: _int("UI_REFRESH_S", 60))


settings = Settings()
