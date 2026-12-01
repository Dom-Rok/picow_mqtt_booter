# picow-aqm — Pico W air-quality monitor

Firmware for a Raspberry Pi Pico W (C, pico-sdk) that reads sensors every 30 s and
publishes the readings over MQTT, plus a small bridge that stores them in
**Supabase** (hosted Postgres) or a local **SQLite** file.

```
 sensors ──► Pico W ──MQTT (QoS 1)──► broker ──► aqm_bridge.py ──► Supabase / SQLite
            RAM queue                 Mosquitto /   (acks only after
            (2 h offline buffer)      HiveMQ Cloud   the row is stored)
               │
               └──USB serial (same JSON)──► PC: serial_reader.py ──► screen / CSV / Supabase / SQLite
```

Why MQTT *and* a database: MQTT is just the transport (lightweight, live, fine for
a microcontroller), the database is the history. The Supabase `service_role` key
stays on the bridge. If it were on the Pico, anyone holding the board could read
it out of flash.

## Repository layout

| Path | What |
|---|---|
| `main.c` | WiFi / DNS / MQTT state machine with auto-reconnect, sampling timer, publish loop |
| `aqm_config.h` | device id, sample interval, queue size, topic root |
| `sensors.c`, `sensors.h` | sensor driver interface + registry |
| `drivers/` | `onboard_temp.c` (RP2040 die temp), `fake_sensor.c` (test data), `template_i2c.c.example` (SHT31 example to copy) |
| `sample_queue.c` | RAM ring buffer of unsent readings |
| `payload.c` | JSON encoding |
| `time_sync.c` | NTP timestamps |
| `crypto_consts_example.h` | broker profiles (local Mosquitto / HiveMQ Cloud / AWS IoT) |
| `bridge/` | MQTT → database bridge, USB serial reader, device simulator |
| `supabase/schema.sql` | tables, indexes, a flat view and a retention example |

## MQTT messages

| Topic | Direction | Payload |
|---|---|---|
| `aqm/<device>/telemetry` | device → | JSON reading, QoS 1 |
| `aqm/<device>/status` | device → | `online` / `offline` (retained; `offline` is the last will) |
| `aqm/<device>/cmd/interval` | → device | seconds between samples, e.g. `60` (5–3600) |

```json
{"device":"aqm-01","boot":"1a2b3c4d","seq":42,"ts":1764590000123,
 "uptime_ms":1260000,"data":{"chip_temp_c":27.31,"co2_ppm":612.00}}
```

`data` holds whatever the sensors produced, so adding a sensor needs no change to
the protocol or the database. `ts` is unix milliseconds, or `null` before the first NTP sync.
Readings taken before the sync still get the right time once the device has synced.
`boot` + `seq` identify a reading uniquely, so a reading delivered twice is stored once.

## USB serial output

The USB cable that powers the board from a PC also carries every reading, as one line per sample:

```
AQM {"device":"aqm-01","boot":"1a2b3c4d","seq":42,"ts":1764590000123,"uptime_ms":1260000,"data":{...}}
```

The JSON is the same as on MQTT, and it is sent at once whether WiFi is up or not. Debug log
lines share the port, and the `AQM ` prefix tells them apart. If no program on the PC is
reading the port, the output is dropped and the firmware is not slowed down. Set
`AQM_SERIAL_OUTPUT 0` in `aqm_config.h` to turn it off.

On the PC (Windows, macOS or Linux), run `bridge/serial_reader.py`. It finds the Pico by its
USB ID and reconnects if the cable is unplugged.

```bash
python serial_reader.py                       # print readings
```

```bash
python serial_reader.py --csv aqm.csv         # also append to a CSV (Excel-friendly)
```

```bash
python serial_reader.py --store               # also store to Supabase/SQLite from .env
```

Use `--port COM5` or `--port /dev/ttyACM0` to choose the port yourself, and `--logs` to also show
debug lines. A serial port can be opened by only one program at a time, so close any serial
monitor before you start the reader.

The serial reader and the MQTT bridge can write to the same database. Each reading is stored
only once, because readings are unique on device, boot and seq.

## Adding sensors

1. `cp drivers/template_i2c.c.example drivers/my_sensor.c` and adapt it. Each driver
   has an `init()` (return `false` if the sensor isn't found) and a `read()` that calls
   `aqm_sample_add(sample, "co2_ppm", value)` once per value.
2. Add the file to `add_executable()` in `CMakeLists.txt`.
3. Register it in the `SENSORS[]` table in `sensors.c`.

Name keys with their unit: `temp_c`, `rh_pct`, `pressure_hpa`, `co2_ppm`, `tvoc_ppb`,
`pm1_0_ugm3`, `pm2_5_ugm3`, `pm10_ugm3`, `voc_index`, `nox_index`.
The template defaults to I2C0 on GP4 (SDA) and GP5 (SCL). Several I2C sensors can
share those two pins. A UART sensor (e.g. PMS5003) follows the same pattern with
`hardware/uart.h`.

If a sensor is missing at boot, the firmware skips it and tries to initialise it
again every 5 minutes.

## Build the firmware

Install pico-sdk as for pico-examples (tested with SDK 2.1.0), then:

```bash
cp crypto_consts_example.h crypto_consts.h   # pick a broker profile, fill it in
```

```bash
cmake -S . -B build -DPICO_BOARD=pico_w -DWIFI_SSID="myssid" -DWIFI_PASSWORD="mypass" -DAQM_DEVICE_ID=aqm-livingroom
```

```bash
cmake --build build -j
```

Hold BOOTSEL, plug in the board, and copy `build/picow_aqm.uf2` onto the drive.
Logs come out on USB serial (115200).

Useful CMake options:
- `-DAQM_FAKE_SENSORS=ON` adds realistic fake temperature, humidity, CO₂ and PM values, so you can test the whole pipeline with no sensors attached.
- `-DAQM_DEVICE_ID=...` sets a unique name for each board.

Other settings (interval, queue length, NTP server, watchdog) are in `aqm_config.h` / `main.c`.

TLS: SNI and hostname checking are set up in `main.c` through
`mbedtls_ssl_set_hostname()`, so the old `mqtt-sni.patch` for lwIP is **no longer needed**.

## Storage: Supabase (recommended) or SQLite

### Supabase
1. Create a project at supabase.com.
2. In the SQL Editor, run `supabase/schema.sql`.
3. Under Project Settings → API, copy the project URL and the `service_role` key into `bridge/.env`.

You get a Postgres database with a web table viewer, SQL, a REST API for a later
dashboard, and backups. At one row every 30 s, a device writes about 300 MB a year. The
free tier holds 500 MB, so `schema.sql` includes an example of pruning old rows.

### SQLite
If no Supabase settings are given, the bridge writes to `aqm.db`. Set both to keep
a local copy as well.

## Run the bridge

The bridge needs a broker. The simplest is Mosquitto on any always-on machine on your LAN
(`apt install mosquitto`). HiveMQ Cloud's free tier works too.

```bash
cd bridge && pip install -r requirements.txt && cp .env.example .env
```

```bash
python aqm_bridge.py
```

To test without hardware, run the simulator in a second terminal:

```bash
python simulate_device.py --interval 5 --count 20
```

The bridge keeps a persistent MQTT session (fixed client id, QoS 1), and it acknowledges a
message only after the database accepted it. Data waits at each stage:
- WiFi or broker down: readings wait in the Pico's RAM queue (240 readings, 2 h at 30 s).
- Bridge down: the broker holds the messages for the bridge's session.
- Database or internet down: the bridge retries with backoff.

Run it as a systemd service or in Docker so it restarts on its own.
