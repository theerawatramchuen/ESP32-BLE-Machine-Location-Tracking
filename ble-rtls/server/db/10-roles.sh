#!/bin/bash
# Read-only role for Grafana (runs once, at first database initialisation)
set -euo pipefail
psql -v ON_ERROR_STOP=1 --username "$POSTGRES_USER" --dbname "$POSTGRES_DB" <<-EOSQL
    CREATE ROLE grafana_ro LOGIN PASSWORD '${GRAFANA_DB_PASSWORD:-change-me}';
    GRANT CONNECT ON DATABASE "$POSTGRES_DB" TO grafana_ro;
    GRANT USAGE ON SCHEMA public TO grafana_ro;
    GRANT SELECT ON gateways, gateway_heartbeats, location_state, alerts, floors, zones,
                    battery_readings, rssi_samples TO grafana_ro;
    -- tags.key must never be readable by Grafana: column-level grant only
    GRANT SELECT (id, active, last_seen, last_battery_mv, battery_pct, battery_days_left) ON tags TO grafana_ro;
EOSQL
