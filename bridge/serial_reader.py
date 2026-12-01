#!/usr/bin/env python3
"""Read air-quality readings from the Pico W over USB serial.

The firmware prints every reading as one line:
    AQM {"device":"aqm-01","boot":"...","seq":42,"ts":...,"data":{...}}
mixed with normal debug log lines. This script picks out the AQM lines and
  * prints them,
  * optionally appends them to a CSV file      (--csv readings.csv)
  * optionally stores them like aqm_bridge.py  (--store: Supabase and/or
    SQLite, configured in .env exactly as for the bridge)

It works without WiFi / MQTT at all. If the MQTT bridge also stores the same
readings, nothing is duplicated: rows are unique on (device, boot, seq).

    python serial_reader.py                      # auto-detect the Pico
    python serial_reader.py --port COM5 --store  # Windows
    python serial_reader.py --port /dev/ttyACM0 --csv aqm.csv --logs
"""

from __future__ import annotations

import argparse
import csv
import logging
import sys
import time
from pathlib import Path

import aqm_bridge as core  # parse_telemetry + storage sinks (loads .env)

PREFIX = "AQM "
PICO_USB_VID = 0x2E8A  # Raspberry Pi

log = logging.getLogger("aqm-serial")


def find_pico_port() -> str | None:
    from serial.tools import list_ports

    for p in list_ports.comports():
        if p.vid == PICO_USB_VID:
            return p.device
    return None


def open_port(port: str | None, baud: int):
    import serial

    while True:
        dev = port or find_pico_port()
        if dev:
            try:
                s = serial.Serial(dev, baud, timeout=1)
                log.info("listening on %s", dev)
                return s
            except serial.SerialException as e:
                log.warning("cannot open %s: %s", dev, e)
        else:
            log.info("waiting for the Pico to be plugged in...")
        time.sleep(3)


class CsvWriter:
    """Appends readings to a CSV; new sensor keys add columns (file is rewritten)."""

    def __init__(self, path: str):
        self.path = Path(path)
        self.fields: list[str] = []
        self.rows: list[dict] = []
        if self.path.exists():
            with self.path.open(newline="") as f:
                r = csv.DictReader(f)
                self.fields = list(r.fieldnames or [])
                self.rows = list(r)
        self.seen = {(r.get("device_id"), r.get("boot_id"), str(r.get("seq"))) for r in self.rows}

    def add(self, rec: dict) -> None:
        key = (rec["device_id"], rec["boot_id"], str(rec["seq"]))
        if key in self.seen:
            return
        self.seen.add(key)
        row = {"measured_at": rec["measured_at"], "device_id": rec["device_id"],
               "boot_id": rec["boot_id"], "seq": rec["seq"], **rec["data"]}
        new = [k for k in row if k not in self.fields]
        if new or not self.path.exists():
            self.fields += new
            self.rows.append(row)
            with self.path.open("w", newline="") as f:
                w = csv.DictWriter(f, self.fields)
                w.writeheader()
                w.writerows(self.rows)
        else:
            self.rows.append(row)
            with self.path.open("a", newline="") as f:
                csv.DictWriter(f, self.fields).writerow(row)


def handle_line(line: str, sinks: list, csv_out: CsvWriter | None, show_logs: bool) -> None:
    if not line.startswith(PREFIX):
        if show_logs and line:
            print(f"  | {line}")
        return
    try:
        rec = core.parse_telemetry("unknown", line[len(PREFIX):].encode())
    except (ValueError, core.PermanentError) as e:
        log.warning("bad line (%s): %s", e, line[:120])
        return

    print(f"{rec['measured_at']} {rec['device_id']} #{rec['seq']} "
          + " ".join(f"{k}={v}" for k, v in rec["data"].items()), flush=True)
    if csv_out:
        csv_out.add(rec)
    for s in sinks:
        delay = 1.0
        while True:  # same policy as the bridge: retry until stored
            try:
                s.insert_reading(rec)
                break
            except core.PermanentError as e:
                log.error("%s rejected reading: %s", s.name, e)
                break
            except Exception as e:
                log.warning("%s store failed (%s), retrying in %.0fs", s.name, e, delay)
                time.sleep(delay)
                delay = min(delay * 2, 30)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port (default: auto-detect Pico)")
    ap.add_argument("--baud", type=int, default=115200, help="ignored by USB CDC, kept for UART adapters")
    ap.add_argument("--store", action="store_true", help="store to Supabase/SQLite configured in .env")
    ap.add_argument("--csv", help="append readings to this CSV file")
    ap.add_argument("--logs", action="store_true", help="also show the firmware's debug log lines")
    ap.add_argument("--file", help="read lines from a file instead of a serial port (testing)")
    args = ap.parse_args()

    logging.basicConfig(level="INFO", format="%(asctime)s %(levelname)s %(message)s")
    sinks = []
    if args.store:
        try:
            sinks = core.make_sinks()
        except ValueError as e:
            log.error("%s", e)
            return 1
    csv_out = CsvWriter(args.csv) if args.csv else None

    if args.file:
        with open(args.file, encoding="utf-8", errors="replace") as f:
            for line in f:
                handle_line(line.strip(), sinks, csv_out, args.logs)
        return 0

    import serial

    try:
        while True:
            ser = open_port(args.port, args.baud)
            try:
                while True:
                    raw = ser.readline()
                    if raw:
                        handle_line(raw.decode("utf-8", errors="replace").strip(),
                                    sinks, csv_out, args.logs)
            except (serial.SerialException, OSError) as e:
                log.warning("serial port lost (%s), reconnecting...", e)
                ser.close()
                time.sleep(2)
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
