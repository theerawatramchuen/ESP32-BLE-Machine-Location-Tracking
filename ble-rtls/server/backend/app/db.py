"""asyncpg helpers shared by the ingest worker, location engine and API."""
from __future__ import annotations

import json
import logging

from .config import settings

log = logging.getLogger(__name__)


async def _init_conn(conn) -> None:
    await conn.set_type_codec("jsonb", encoder=json.dumps, decoder=json.loads, schema="pg_catalog")
    await conn.set_type_codec("json", encoder=json.dumps, decoder=json.loads, schema="pg_catalog")


async def create_pool(min_size: int = 1, max_size: int = 10):
    import asyncpg   # imported lazily so pure modules can be unit-tested without the driver

    return await asyncpg.create_pool(settings.database_url, min_size=min_size, max_size=max_size,
                                     init=_init_conn, command_timeout=60)


async def raise_alert(conn, type_: str, severity: str, subject_type: str, subject_id: str,
                      message: str, data: dict | None = None, machine_id: str | None = None) -> None:
    """Open (or refresh) one alert per (type, subject) until it is resolved."""
    await conn.execute(
        """
        INSERT INTO alerts (type, severity, subject_type, subject_id, machine_id, message, data)
        VALUES ($1, $2, $3, $4, $5, $6, $7)
        ON CONFLICT (type, subject_id) WHERE resolved_at IS NULL
        DO UPDATE SET severity = EXCLUDED.severity, message = EXCLUDED.message,
                      data = EXCLUDED.data, machine_id = EXCLUDED.machine_id, updated_at = now()
        """,
        type_, severity, subject_type, subject_id, machine_id, message, data or {})


async def resolve_alerts_except(conn, type_: str, still_active: list[str]) -> None:
    await conn.execute(
        "UPDATE alerts SET resolved_at = now() "
        "WHERE type = $1 AND resolved_at IS NULL AND NOT (subject_id = ANY($2::text[]))",
        type_, still_active)
