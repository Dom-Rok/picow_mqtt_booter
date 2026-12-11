"""Storage helpers shared by the PC-side scripts.

Loads .env next to this file, parses the firmware's JSON reading format and
stores readings in Supabase (service key, PC only) and/or a local SQLite file.
Inserts are idempotent on (device_id, boot_id, seq), so a reading the Pico
already uploaded itself is never stored twice.
"""

from __future__ import annotations

import json
import os
import sqlite3
import urllib.error
import urllib.request
from datetime import datetime, timezone
from pathlib import Path


def load_dotenv(path: Path) -> None:
    if not path.exists():
        return
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        os.environ.setdefault(key.strip(), value.strip().strip('"').strip("'"))


load_dotenv(Path(__file__).with_name(".env"))

SUPABASE_URL = os.environ.get("SUPABASE_URL", "").rstrip("/")
SUPABASE_SERVICE_KEY = os.environ.get("SUPABASE_SERVICE_KEY", "")
SQLITE_PATH = os.environ.get("SQLITE_PATH", "" if SUPABASE_URL else "aqm.db")


class PermanentError(Exception):
    """The record is invalid / rejected; retrying won't help."""


class SupabaseSink:
    name = "supabase"

    def __init__(self, url: str, key: str):
        self.url = url
        self.headers = {
            "apikey": key,
            "Authorization": f"Bearer {key}",
            "Content-Type": "application/json",
            "Prefer": "resolution=ignore-duplicates,return=minimal",
        }

    def insert_reading(self, r: dict) -> None:
        row = {k: r[k] for k in ("device_id", "boot_id", "seq", "measured_at", "data")}
        req = urllib.request.Request(
            f"{self.url}/rest/v1/readings?on_conflict=device_id,boot_id,seq",
            data=json.dumps(row).encode(),
            headers=self.headers,
            method="POST",
        )
        try:
            with urllib.request.urlopen(req, timeout=15) as resp:
                resp.read()
        except urllib.error.HTTPError as e:
            detail = e.read().decode(errors="replace")[:300]
            if 400 <= e.code < 500 and e.code not in (401, 403, 408, 429):
                raise PermanentError(f"HTTP {e.code}: {detail}") from e
            raise RuntimeError(f"HTTP {e.code}: {detail}") from e


class SqliteSink:
    name = "sqlite"

    def __init__(self, path: str):
        self.db = sqlite3.connect(path)
        self.db.executescript(
            """
            create table if not exists readings (
                id integer primary key,
                device_id text not null,
                boot_id text not null,
                seq integer not null,
                measured_at text not null,
                received_at text not null,
                data text not null,
                unique (device_id, boot_id, seq)
            );
            create index if not exists readings_device_time_idx
                on readings (device_id, measured_at);
            """
        )

    def insert_reading(self, r: dict) -> None:
        with self.db:
            self.db.execute(
                "insert or ignore into readings "
                "(device_id, boot_id, seq, measured_at, received_at, data) "
                "values (?, ?, ?, ?, ?, ?)",
                (r["device_id"], r["boot_id"], r["seq"], r["measured_at"],
                 r["received_at"], json.dumps(r["data"])),
            )


def make_sinks() -> list:
    """Storage backends configured via SUPABASE_* / SQLITE_PATH in .env."""
    sinks: list = []
    if SUPABASE_URL:
        if not SUPABASE_SERVICE_KEY:
            raise ValueError("SUPABASE_URL set but SUPABASE_SERVICE_KEY missing")
        sinks.append(SupabaseSink(SUPABASE_URL, SUPABASE_SERVICE_KEY))
    if SQLITE_PATH:
        sinks.append(SqliteSink(SQLITE_PATH))
    if not sinks:
        raise ValueError("no storage configured (set SUPABASE_URL or SQLITE_PATH)")
    return sinks


def parse_reading(payload: bytes | str) -> dict:
    """Turn one firmware JSON reading into a row for the `readings` table."""
    try:
        msg = json.loads(payload)
    except ValueError as e:
        raise PermanentError(f"invalid JSON: {e}") from e
    if not isinstance(msg, dict) or not isinstance(msg.get("data"), dict):
        raise PermanentError("missing 'data' object")

    received = datetime.now(timezone.utc)
    ts = msg.get("ts")
    if isinstance(ts, (int, float)) and ts > 1_600_000_000_000:  # sane unix ms
        measured = datetime.fromtimestamp(ts / 1000, timezone.utc)
    else:
        measured = received  # device has no NTP time yet

    data = {k: v for k, v in msg["data"].items() if isinstance(v, (int, float))}
    return {
        "device_id": str(msg.get("device") or "unknown"),
        "boot_id": str(msg.get("boot", "unknown")),
        "seq": int(msg.get("seq", int(received.timestamp()))),
        "measured_at": measured.isoformat(timespec="milliseconds"),
        "received_at": received.isoformat(timespec="milliseconds"),
        "data": data,
    }
