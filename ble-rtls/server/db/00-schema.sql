-- BLE machine location tracking – core data model (handoff §8.2)
-- PostgreSQL 15+ with TimescaleDB (falls back to plain tables if the extension is absent)

DO $$ BEGIN
    CREATE EXTENSION IF NOT EXISTS timescaledb;
EXCEPTION WHEN OTHERS THEN
    RAISE NOTICE 'TimescaleDB not available – using plain PostgreSQL tables';
END $$;

CREATE TABLE IF NOT EXISTS floors (
    id          text PRIMARY KEY,                 -- e.g. 'B1-F2'
    building    text NOT NULL,
    name        text NOT NULL,
    width_m     double precision NOT NULL,
    height_m    double precision NOT NULL,
    plan_url    text,                             -- floor plan image (scaled to width/height)
    sort_order  int NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS zones (
    id          text PRIMARY KEY,                 -- e.g. 'B1-F2-C07'
    floor_id    text NOT NULL REFERENCES floors(id) ON DELETE CASCADE,
    name        text NOT NULL,
    area        text,
    polygon     jsonb NOT NULL,                   -- [[x,y],...] metres, origin top-left
    cx          double precision NOT NULL,
    cy          double precision NOT NULL
);
CREATE INDEX IF NOT EXISTS zones_floor_idx ON zones(floor_id);

CREATE TABLE IF NOT EXISTS gateways (
    id              text PRIMARY KEY,             -- == client certificate CN
    name            text,
    floor_id        text REFERENCES floors(id) ON DELETE SET NULL,
    zone_id         text REFERENCES zones(id) ON DELETE SET NULL,
    x_m             double precision,
    y_m             double precision,
    z_m             double precision,
    status          text NOT NULL DEFAULT 'UNKNOWN',   -- ONLINE | OFFLINE | UNKNOWN
    last_heartbeat  timestamptz,
    last_data       timestamptz,
    ip              text,
    fw              text,
    uptime_s        bigint,
    info            jsonb,
    enabled         boolean NOT NULL DEFAULT true,
    created_at      timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS machines (
    id          text PRIMARY KEY,                 -- asset number
    name        text NOT NULL,
    area        text,
    home_floor  text REFERENCES floors(id) ON DELETE SET NULL,
    notes       text,
    active      boolean NOT NULL DEFAULT true,
    created_at  timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX IF NOT EXISTS machines_name_idx ON machines (lower(name));

CREATE TABLE IF NOT EXISTS tags (
    id                  text PRIMARY KEY,         -- 8 hex chars, lower case
    key                 bytea,                    -- 128-bit HMAC key (restrict DB access!)
    hw_rev              text,
    battery_type        text DEFAULT 'LiPo 1S',
    capacity_mah        int NOT NULL DEFAULT 2000,
    interval_s          int NOT NULL DEFAULT 120,
    install_date        date,
    active              boolean NOT NULL DEFAULT true,
    max_counter         bigint,
    max_counter_at      timestamptz,
    last_seen           timestamptz,
    last_battery_mv     int,
    last_battery_at     timestamptz,
    last_flags          int,
    battery_pct         real,
    battery_days_left   real,
    battery_method      text,
    battery_est_at      timestamptz,
    created_at          timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS tag_machine_map (
    id          bigserial PRIMARY KEY,
    tag_id      text NOT NULL REFERENCES tags(id) ON DELETE CASCADE,
    machine_id  text NOT NULL REFERENCES machines(id) ON DELETE CASCADE,
    valid_from  timestamptz NOT NULL DEFAULT now(),
    valid_to    timestamptz,
    note        text
);
CREATE UNIQUE INDEX IF NOT EXISTS tmm_tag_current ON tag_machine_map(tag_id) WHERE valid_to IS NULL;
CREATE UNIQUE INDEX IF NOT EXISTS tmm_machine_current ON tag_machine_map(machine_id) WHERE valid_to IS NULL;

CREATE TABLE IF NOT EXISTS rssi_samples (
    time        timestamptz NOT NULL,             -- last packet in the gateway batch
    tag_id      text NOT NULL,
    gateway_id  text NOT NULL,
    n           smallint NOT NULL,
    rssi_max    smallint NOT NULL,
    rssi_med    smallint NOT NULL,
    counter     bigint
);
CREATE INDEX IF NOT EXISTS rssi_tag_time_idx ON rssi_samples (tag_id, time DESC);
CREATE INDEX IF NOT EXISTS rssi_time_idx ON rssi_samples (time DESC);

CREATE TABLE IF NOT EXISTS location_state (
    tag_id          text PRIMARY KEY REFERENCES tags(id) ON DELETE CASCADE,
    zone_id         text REFERENCES zones(id) ON DELETE SET NULL,
    floor_id        text REFERENCES floors(id) ON DELETE SET NULL,
    state           text NOT NULL,
    confidence      int NOT NULL DEFAULT 0,
    candidate_zone  text,
    candidate_count int NOT NULL DEFAULT 0,
    n_gateways      int NOT NULL DEFAULT 0,
    margin_db       real,
    last_seen       timestamptz,
    since           timestamptz,
    usual_gateways  text[] NOT NULL DEFAULT '{}',
    top             jsonb,
    updated_at      timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS location_events (
    id          bigserial PRIMARY KEY,
    time        timestamptz NOT NULL DEFAULT now(),
    tag_id      text NOT NULL,
    machine_id  text,
    event_type  text NOT NULL,                    -- INITIAL | RELOCATED
    from_zone   text,
    to_zone     text,
    confidence  int,
    detail      jsonb
);
CREATE INDEX IF NOT EXISTS le_machine_time ON location_events (machine_id, time DESC);
CREATE INDEX IF NOT EXISTS le_tag_time ON location_events (tag_id, time DESC);

CREATE TABLE IF NOT EXISTS battery_readings (
    time    timestamptz NOT NULL,
    tag_id  text NOT NULL,
    mv      int NOT NULL,
    flags   int NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS batt_tag_time ON battery_readings (tag_id, time DESC);

CREATE TABLE IF NOT EXISTS gateway_heartbeats (
    time            timestamptz NOT NULL,
    gateway_id      text NOT NULL,
    online          boolean NOT NULL,
    uptime_s        bigint,
    adv_reports     bigint,
    tag_reports     bigint,
    tags_last_win   int,
    dropped         bigint,
    heap            bigint,
    min_heap        bigint,
    temp_c          real,
    mqtt_reconnects int
);
CREATE INDEX IF NOT EXISTS hb_gw_time ON gateway_heartbeats (gateway_id, time DESC);

CREATE TABLE IF NOT EXISTS alerts (
    id              bigserial PRIMARY KEY,
    type            text NOT NULL,      -- LOW_BATTERY | MISSING_TAG | GATEWAY_OFFLINE | TAMPER | REPLAY
    severity        text NOT NULL,      -- info | warning | critical
    subject_type    text NOT NULL,      -- tag | gateway
    subject_id      text NOT NULL,
    machine_id      text,
    message         text NOT NULL,
    data            jsonb,
    created_at      timestamptz NOT NULL DEFAULT now(),
    updated_at      timestamptz NOT NULL DEFAULT now(),
    acked_at        timestamptz,
    acked_by        text,
    resolved_at     timestamptz
);
CREATE UNIQUE INDEX IF NOT EXISTS alerts_open_uniq ON alerts (type, subject_id) WHERE resolved_at IS NULL;
CREATE INDEX IF NOT EXISTS alerts_created ON alerts (created_at DESC);

CREATE TABLE IF NOT EXISTS maintenance_log (
    id          bigserial PRIMARY KEY,
    time        timestamptz NOT NULL DEFAULT now(),
    tag_id      text,
    machine_id  text,
    action      text NOT NULL,      -- BATTERY_SWAP | CHARGE | INSTALL | REMOVE | REPAIR | NOTE
    user_name   text,
    note        text
);
CREATE INDEX IF NOT EXISTS ml_tag_time ON maintenance_log (tag_id, time DESC);

CREATE TABLE IF NOT EXISTS unknown_tags (
    tag_id          text PRIMARY KEY,
    first_seen      timestamptz NOT NULL,
    last_seen       timestamptz NOT NULL,
    last_gateway    text,
    last_rssi       int,
    flags           int,
    reason          text,             -- UNREGISTERED | UNPROVISIONED
    seen_count      bigint NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS zone_fingerprints (
    zone_id     text NOT NULL REFERENCES zones(id) ON DELETE CASCADE,
    gateway_id  text NOT NULL,
    mean_rssi   real NOT NULL,
    std_rssi    real,
    n           int NOT NULL,
    updated_at  timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (zone_id, gateway_id)
);

-- ---------------------------------------------------------------- TimescaleDB policies
DO $$ BEGIN
    IF EXISTS (SELECT 1 FROM pg_extension WHERE extname = 'timescaledb') THEN
        PERFORM create_hypertable('rssi_samples', 'time', chunk_time_interval => INTERVAL '1 day', if_not_exists => TRUE);
        PERFORM create_hypertable('battery_readings', 'time', chunk_time_interval => INTERVAL '30 days', if_not_exists => TRUE);
        PERFORM create_hypertable('gateway_heartbeats', 'time', chunk_time_interval => INTERVAL '7 days', if_not_exists => TRUE);

        ALTER TABLE rssi_samples SET (timescaledb.compress, timescaledb.compress_segmentby = 'tag_id');
        PERFORM add_compression_policy('rssi_samples', INTERVAL '3 days', if_not_exists => TRUE);
        -- raw RSSI kept 60 days (handoff: 30-90 days); zone events kept permanently
        PERFORM add_retention_policy('rssi_samples', INTERVAL '60 days', if_not_exists => TRUE);
        PERFORM add_retention_policy('gateway_heartbeats', INTERVAL '90 days', if_not_exists => TRUE);
        PERFORM add_retention_policy('battery_readings', INTERVAL '5 years', if_not_exists => TRUE);
    END IF;
END $$;
