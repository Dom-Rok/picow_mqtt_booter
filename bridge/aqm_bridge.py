#!/usr/bin/env python3
"""MQTT -> database bridge for the Pico W air-quality monitor.

Subscribes to   <root>/+/telemetry   and   <root>/+/status
and stores every reading in Supabase (Postgres) and/or a local SQLite file.

Reliability:
  * persistent MQTT session (fixed client id, clean_session=False, QoS 1):
    while the bridge is down the broker keeps the messages for it
  * a message is only acknowledged to the broker after it was stored, and
    storage is retried with backoff until it succeeds (e.g. internet outage)
  * inserts are idempotent (device_id, boot_id, seq), so redeliveries are harmless

Configuration via environment variables (or a .env file next to this script),
see .env.example.
"""

from __future__ import annotations

import json
import logging
import os
import queue
import signal
import sqlite3
import ssl
import sys
import threading
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

import paho.mqtt.client as mqtt

log = logging.getLogger("aqm-bridge")


# ---------------------------------------------------------------------------
# config
# ---------------------------------------------------------------------------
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

MQTT_HOST = os.environ.get("MQTT_HOST", "localhost")
MQTT_PORT = int(os.environ.get("MQTT_PORT", "1883"))
MQTT_USER = os.environ.get("MQTT_USER") or None
MQTT_PASS = os.environ.get("MQTT_PASS") or None
MQTT_TLS = os.environ.get("MQTT_TLS", "0") == "1"
MQTT_CLIENT_ID = os.environ.get("MQTT_CLIENT_ID", "aqm-bridge")
TOPIC_ROOT = os.environ.get("AQM_TOPIC_ROOT", "aqm")

SUPABASE_URL = os.environ.get("SUPABASE_URL", "").rstrip("/")
SUPABASE_KEY = os.environ.get("SUPABASE_SERVICE_KEY", "")
SQLITE_PATH = os.environ.get("SQLITE_PATH", "" if SUPABASE_URL else "aqm.db")


class PermanentError(Exception):
    """The record is invalid / rejected; retrying won't help."""


# ---------------------------------------------------------------------------
# storage backends
# ---------------------------------------------------------------------------
class SupabaseSink:
    name = "supabase"

    def __init__(self, url: str, key: str):
        self.url = url
        self.headers = {
            "apikey": key,
            "Authorization": f"Bearer {key}",
            "Content-Type": "application/json",
        }

    def _post(self, path: str, body: dict, prefer: str) -> None:
        req = urllib.request.Request(
            f"{self.url}/rest/v1/{path}",
            data=json.dumps(body).encode(),
            headers={**self.headers, "Prefer": prefer},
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

    def insert_reading(self, r: dict) -> None:
        self._post(
            "readings?on_conflict=device_id,boot_id,seq",
            r,
            "resolution=ignore-duplicates,return=minimal",
        )

    def upsert_device(self, device_id: str, status: str) -> None:
        self._post(
            "devices?on_conflict=device_id",
            {"device_id": device_id, "status": status, "last_seen": now_iso()},
            "resolution=merge-duplicates,return=minimal",
        )


class SqliteSink:
    name = "sqlite"

    def __init__(self, path: str):
        self.db = sqlite3.connect(path, check_same_thread=False)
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
            create table if not exists devices (
                device_id text primary key,
                status text,
                last_seen text not null
            );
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

    def upsert_device(self, device_id: str, status: str) -> None:
        with self.db:
            self.db.execute(
                "insert into devices (device_id, status, last_seen) values (?, ?, ?) "
                "on conflict(device_id) do update set status=excluded.status, "
                "last_seen=excluded.last_seen",
                (device_id, status, now_iso()),
            )


def make_sinks() -> list:
    """Storage backends configured via SUPABASE_* / SQLITE_PATH."""
    sinks: list = []
    if SUPABASE_URL:
        if not SUPABASE_KEY:
            raise ValueError("SUPABASE_URL set but SUPABASE_SERVICE_KEY missing")
        sinks.append(SupabaseSink(SUPABASE_URL, SUPABASE_KEY))
    if SQLITE_PATH:
        sinks.append(SqliteSink(SQLITE_PATH))
    if not sinks:
        raise ValueError("no storage configured (set SUPABASE_URL or SQLITE_PATH)")
    return sinks


def now_iso() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


# ---------------------------------------------------------------------------
# message parsing
# ---------------------------------------------------------------------------
def parse_telemetry(topic_device: str, payload: bytes) -> dict:
    try:
        msg = json.loads(payload)
    except ValueError as e:
        raise PermanentError(f"invalid JSON: {e}") from e
    if not isinstance(msg, dict) or not isinstance(msg.get("data"), dict):
        raise PermanentError("missing 'data' object")

    device = str(msg.get("device") or topic_device)
    received = datetime.now(timezone.utc)
    ts = msg.get("ts")
    if isinstance(ts, (int, float)) and ts > 1_600_000_000_000:  # sane unix ms
        measured = datetime.fromtimestamp(ts / 1000, timezone.utc)
    else:
        measured = received  # device has no NTP time yet

    data = {k: v for k, v in msg["data"].items() if isinstance(v, (int, float))}
    return {
        "device_id": device,
        "boot_id": str(msg.get("boot", "unknown")),
        "seq": int(msg.get("seq", int(received.timestamp()))),
        "measured_at": measured.isoformat(timespec="milliseconds"),
        "received_at": received.isoformat(timespec="milliseconds"),
        "data": data,
    }


# ---------------------------------------------------------------------------
# bridge
# ---------------------------------------------------------------------------
class Bridge:
    def __init__(self, sinks: list):
        self.sinks = sinks
        self.work: queue.Queue = queue.Queue()
        self.stop = threading.Event()
        self.stored = 0

        self.client = mqtt.Client(
            mqtt.CallbackAPIVersion.VERSION2,
            client_id=MQTT_CLIENT_ID,
            clean_session=False,
            manual_ack=True,
        )
        if MQTT_USER:
            self.client.username_pw_set(MQTT_USER, MQTT_PASS)
        if MQTT_TLS:
            self.client.tls_set(cert_reqs=ssl.CERT_REQUIRED)
        self.client.reconnect_delay_set(1, 60)
        self.client.on_connect = self.on_connect
        self.client.on_disconnect = self.on_disconnect
        self.client.on_message = self.on_message

    # MQTT thread ------------------------------------------------------------
    def on_connect(self, client, userdata, flags, reason_code, properties):
        if reason_code.is_failure:
            log.error("MQTT connect failed: %s", reason_code)
            return
        log.info("MQTT connected to %s:%d", MQTT_HOST, MQTT_PORT)
        client.subscribe([(f"{TOPIC_ROOT}/+/telemetry", 1), (f"{TOPIC_ROOT}/+/status", 1)])

    def on_disconnect(self, client, userdata, flags, reason_code, properties):
        log.warning("MQTT disconnected (%s), reconnecting...", reason_code)

    def on_message(self, client, userdata, msg):
        self.work.put(msg)

    # storage thread ---------------------------------------------------------
    def store(self, msg) -> None:
        parts = msg.topic.split("/")
        if len(parts) != 3:
            return
        _, device, kind = parts
        if kind == "status":
            status = msg.payload.decode(errors="replace")[:32]
            log.info("%s is %s", device, status)
            for s in self.sinks:
                s.upsert_device(device, status)
        elif kind == "telemetry":
            r = parse_telemetry(device, msg.payload)
            for s in self.sinks:
                s.insert_reading(r)
            self.stored += 1
            log.info("%s #%s %s", r["device_id"], r["seq"],
                     " ".join(f"{k}={v}" for k, v in r["data"].items()))

    def worker(self) -> None:
        while not self.stop.is_set():
            try:
                msg = self.work.get(timeout=0.5)
            except queue.Empty:
                continue
            delay = 1.0
            while not self.stop.is_set():
                try:
                    self.store(msg)
                    break
                except PermanentError as e:
                    log.error("dropping message on %s: %s", msg.topic, e)
                    break
                except Exception as e:  # network / db down: keep retrying
                    log.warning("store failed (%s), retrying in %.0fs", e, delay)
                    self.stop.wait(delay)
                    delay = min(delay * 2, 60)
            else:
                return  # stopping: don't ack, broker will redeliver
            if msg.qos > 0:
                self.client.ack(msg.mid, msg.qos)

    def run(self) -> None:
        t = threading.Thread(target=self.worker, daemon=True)
        t.start()
        self.client.connect_async(MQTT_HOST, MQTT_PORT, keepalive=60)
        self.client.loop_start()
        try:
            while not self.stop.is_set():
                self.stop.wait(1)
        finally:
            self.client.loop_stop()
            self.client.disconnect()
            t.join(timeout=5)
            log.info("stopped, %d readings stored", self.stored)


def main() -> int:
    logging.basicConfig(level=os.environ.get("LOG_LEVEL", "INFO"),
                        format="%(asctime)s %(levelname)s %(message)s")
    try:
        sinks = make_sinks()
    except ValueError as e:
        log.error("%s", e)
        return 1
    log.info("storing to: %s", ", ".join(
        s.name + (f" ({SQLITE_PATH})" if s.name == "sqlite" else "") for s in sinks))

    bridge = Bridge(sinks)
    signal.signal(signal.SIGINT, lambda *_: bridge.stop.set())
    signal.signal(signal.SIGTERM, lambda *_: bridge.stop.set())
    bridge.run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
