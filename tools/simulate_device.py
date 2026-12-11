#!/usr/bin/env python3
"""Pretend to be a Pico W air-quality monitor.

Uploads fake readings to Supabase exactly like the firmware does: the
publishable/anon key plus the device's own token in `x-device-token`. Use it
to test the schema, the device token and your dashboards before the hardware
exists. Settings come from .env (SUPABASE_URL, SUPABASE_PUBLISHABLE_KEY,
AQM_DEVICE_ID, AQM_DEVICE_TOKEN) or the command line.

    python simulate_device.py --interval 5 --count 10
"""

import argparse
import json
import math
import os
import random
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone

import storage  # loads .env

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument("--url", default=storage.SUPABASE_URL, help="https://<project>.supabase.co")
p.add_argument("--key", default=os.environ.get("SUPABASE_PUBLISHABLE_KEY"),
               help="publishable (sb_publishable_...) or anon key, as on the Pico")
p.add_argument("--device", default=os.environ.get("AQM_DEVICE_ID", "aqm-sim"))
p.add_argument("--token", default=os.environ.get("AQM_DEVICE_TOKEN"),
               help="the device's token registered in device_tokens")
p.add_argument("--interval", type=float, default=30)
p.add_argument("--count", type=int, default=0, help="0 = forever")
args = p.parse_args()
if not (args.url and args.key and args.token):
    sys.exit("need --url, --key and --token (or SUPABASE_URL, SUPABASE_PUBLISHABLE_KEY "
             "and AQM_DEVICE_TOKEN in .env)")

headers = {
    "apikey": args.key,
    "x-device-token": args.token,
    "Content-Type": "application/json",
    "Prefer": "resolution=ignore-duplicates,return=minimal",
}
if args.key.startswith("eyJ"):  # legacy anon JWT also goes in Authorization
    headers["Authorization"] = f"Bearer {args.key}"
endpoint = f"{args.url.rstrip('/')}/rest/v1/readings?on_conflict=device_id,boot_id,seq"

boot = f"{random.getrandbits(32):08x}"
start = time.time()
seq = 0
while args.count == 0 or seq < args.count:
    t = time.time() - start
    wave = math.sin(t / 600)
    row = {
        "device_id": args.device,
        "boot_id": boot,
        "seq": seq,
        "measured_at": datetime.now(timezone.utc).isoformat(timespec="milliseconds"),
        "data": {
            "temp_c": round(21.5 + 1.5 * wave + random.uniform(-0.1, 0.1), 2),
            "rh_pct": round(45 - 5 * wave + random.uniform(-0.5, 0.5), 2),
            "co2_ppm": round(650 + 250 * wave + random.uniform(-10, 10), 2),
            "pm2_5_ugm3": round(8 + 4 * wave + random.uniform(-0.5, 0.5), 2),
            "pm10_ugm3": round(14 + 6 * wave + random.uniform(-1, 1), 2),
        },
    }
    req = urllib.request.Request(endpoint, data=json.dumps([row]).encode(),
                                 headers=headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            print(f"HTTP {resp.status} stored #{seq}", row["data"])
    except urllib.error.HTTPError as e:
        print(f"HTTP {e.code}: {e.read().decode(errors='replace')[:300]}")
        if e.code in (401, 403):
            sys.exit("rejected: check the key, the token and the device_tokens row")
    except urllib.error.URLError as e:
        print(f"network error: {e.reason}")
    seq += 1
    if args.count == 0 or seq < args.count:
        time.sleep(args.interval)
