#!/usr/bin/env python3
"""Pretend to be a Pico W air-quality monitor.

Publishes messages in exactly the firmware's format, so the broker, bridge
and database can be tested before the hardware exists.

    python simulate_device.py --interval 5 --count 10
"""

import argparse
import json
import math
import os
import random
import ssl
import time

import paho.mqtt.client as mqtt

p = argparse.ArgumentParser()
p.add_argument("--host", default=os.environ.get("MQTT_HOST", "localhost"))
p.add_argument("--port", type=int, default=int(os.environ.get("MQTT_PORT", "1883")))
p.add_argument("--user", default=os.environ.get("MQTT_USER"))
p.add_argument("--password", default=os.environ.get("MQTT_PASS"))
p.add_argument("--tls", action="store_true", default=os.environ.get("MQTT_TLS") == "1")
p.add_argument("--device", default="aqm-sim")
p.add_argument("--root", default=os.environ.get("AQM_TOPIC_ROOT", "aqm"))
p.add_argument("--interval", type=float, default=30)
p.add_argument("--count", type=int, default=0, help="0 = forever")
args = p.parse_args()

status_topic = f"{args.root}/{args.device}/status"
c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=args.device)
if args.user:
    c.username_pw_set(args.user, args.password)
if args.tls:
    c.tls_set(cert_reqs=ssl.CERT_REQUIRED)
c.will_set(status_topic, "offline", qos=1, retain=True)
c.connect(args.host, args.port, keepalive=60)
c.loop_start()
c.publish(status_topic, "online", qos=1, retain=True)

boot = f"{random.getrandbits(32):08x}"
start = time.time()
seq = 0
try:
    while args.count == 0 or seq < args.count:
        t = time.time() - start
        wave = math.sin(t / 600)
        msg = {
            "device": args.device,
            "boot": boot,
            "seq": seq,
            "ts": int(time.time() * 1000),
            "uptime_ms": int(t * 1000),
            "data": {
                "temp_c": round(21.5 + 1.5 * wave + random.uniform(-0.1, 0.1), 2),
                "rh_pct": round(45 - 5 * wave + random.uniform(-0.5, 0.5), 2),
                "co2_ppm": round(650 + 250 * wave + random.uniform(-10, 10), 2),
                "pm2_5_ugm3": round(8 + 4 * wave + random.uniform(-0.5, 0.5), 2),
                "pm10_ugm3": round(14 + 6 * wave + random.uniform(-1, 1), 2),
            },
        }
        c.publish(f"{args.root}/{args.device}/telemetry", json.dumps(msg), qos=1).wait_for_publish()
        print("sent", msg)
        seq += 1
        if args.count == 0 or seq < args.count:
            time.sleep(args.interval)
finally:
    c.publish(status_topic, "offline", qos=1, retain=True).wait_for_publish()
    c.loop_stop()
    c.disconnect()
