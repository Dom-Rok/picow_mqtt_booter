# picow-aqm — Pico W air-quality monitor

Firmware for a Raspberry Pi Pico W (C, pico-sdk). It reads sensors every 30 s and sends the
readings over HTTPS **straight into Supabase** (hosted Postgres). No server or always-on PC is
needed. Every reading also goes out on the USB serial port.

```
 sensors ──► Pico W ──HTTPS──► Supabase  (table `readings`)
            RAM queue
            (2 h offline buffer)
               │
               └──USB serial ("AQM {json}")──► PC: serial_reader.py ──► screen / CSV / DB
```

There is an optional MQTT mode (`-DAQM_UPLINK=MQTT`) for Home Assistant / Node-RED setups. It
needs a broker and `bridge/aqm_bridge.py`, see [MQTT mode](#optional-mqtt-mode) at the end.

## Setup in 5 steps

### 1. Supabase project
1. Create a free project at supabase.com.
2. Open **SQL Editor → New query**, paste all of `supabase/schema.sql`, and click **Run**.
3. Register your board with a long random token, e.g. from `openssl rand -hex 24`:
   ```sql
   insert into public.device_tokens (device_id, token_hash)
   values ('aqm-01', encode(sha256('PUT-YOUR-TOKEN-HERE'::bytea), 'hex'));
   ```

### 2. Secrets
```bash
cp secrets_example.h secrets.h
```
Fill in `secrets.h` (it is git-ignored):
- `SUPABASE_HOST`: the project URL without `https://`, e.g. `abcd1234.supabase.co`
- `SUPABASE_KEY`: the **publishable** key (`sb_publishable_…`), or the **anon** key (`eyJ…`) on
  older projects. Find it under Project Settings → API Keys. **Never use the secret /
  service_role key on the board.**
- `AQM_DEVICE_TOKEN`: the same token you registered in step 1

### 3. Build
Install pico-sdk as for pico-examples (tested with SDK 2.1.0), then:

```bash
cmake -S . -B build -DPICO_BOARD=pico_w -DWIFI_SSID="myssid" -DWIFI_PASSWORD="mypass" -DAQM_DEVICE_ID=aqm-01
```

```bash
cmake --build build -j
```

`AQM_DEVICE_ID` must match the `device_id` you registered. Add `-DAQM_FAKE_SENSORS=ON` to get
realistic fake temperature, humidity, CO₂ and PM values before any sensors are wired up.

### 4. Flash
Hold BOOTSEL, plug in the board, and copy `build/picow_aqm.uf2` onto the drive. The onboard LED
lights up once readings are reaching Supabase.

### 5. Look at the data
In Supabase, use **Table Editor → readings**, or SQL:
```sql
select * from readings_flat order by measured_at desc limit 50;
select * from device_last_seen;      -- is my monitor alive?
```

## How the upload works

- **Batching.** Every reading goes into a RAM queue (240 readings, 2 h at 30 s). The Pico sends
  queued readings in one HTTPS request (up to 20 per request) to
  `POST /rest/v1/readings?on_conflict=device_id,boot_id,seq`.
- **Delete only after success.** A reading leaves the queue only after Supabase answers `2xx`.
  WiFi or internet outages, timeouts and `5xx` errors are retried with backoff (5 s up to 5 min).
- **Duplicates.** A reading sent twice is stored once, because it is unique on device, boot and seq.
- **Bad rows.** If Supabase rejects the data itself (`400`), the Pico re-sends one reading at a
  time to find the bad one. It drops only that reading, so one bad reading can't block the queue.
- **Wrong key or token.** On `401`/`403` the readings are kept, and the log tells you to check
  the key, the token and the `device_tokens` table.
- **Timestamps.** Upload waits for the first internet time sync, a few seconds after WiFi
  connects. Readings taken before the sync still get correct timestamps.
- **Certificate check.** The TLS certificate is checked against the root CAs in
  `supabase_ca.h` (Let's Encrypt and Google Trust Services, valid until 2035+). The check is
  required, so a fake server is refused.
- **Fewer requests.** Set `AQM_UPLOAD_INTERVAL_S` in `aqm_config.h` (e.g. `300`) to upload in
  bunches. That means fewer TLS handshakes and less power, with the same data.

### Security model
The publishable/anon key is public by design. Here it can only do what the row-level security
policies in `schema.sql` allow:
- **Insert** rows, and only when the `x-device-token` header matches the hash stored for that
  `device_id`. A stolen board can be locked out by deleting its `device_tokens` row.
- **Nothing else**: it can't read your data, update or delete anything, or see the tokens.

To let a public dashboard read the data with the publishable key, grant that explicitly. The
SQL for it is commented in `schema.sql`.

## Repository layout

| Path | What |
|---|---|
| `main.c` | WiFi with auto-reconnect, NTP, sampling timer, serial output, watchdog |
| `uplink_supabase.c` | HTTPS client that sends readings straight into Supabase (default) |
| `uplink_mqtt.c` | Optional MQTT uplink |
| `uplink.h` | Interface shared by both uplinks |
| `aqm_config.h` | Device id, sample/upload interval, batch size, queue size |
| `secrets_example.h` | Template for `secrets.h`: Supabase host/key/token, MQTT broker profiles |
| `supabase_ca.h` | Root certificates used to verify the server |
| `sensors.c`, `sensors.h` | Sensor driver interface and registry |
| `drivers/` | `onboard_temp.c` (RP2040 die temperature), `fake_sensor.c` (test data), `template_i2c.c.example` (SHT31 example to copy) |
| `sample_queue.c` | RAM ring buffer of readings not yet uploaded |
| `payload.c` | JSON encoding (Supabase rows, MQTT/serial messages) |
| `time_sync.c` | NTP timestamps |
| `supabase/schema.sql` | Tables, device-token security, views, retention example |
| `bridge/` | `serial_reader.py` (USB serial on the PC), and for MQTT mode `aqm_bridge.py` and `simulate_device.py` |

## USB serial output

The USB cable that powers the board from a PC also carries every reading, as one line per sample:

```
AQM {"device":"aqm-01","boot":"1a2b3c4d","seq":42,"ts":1764590000123,"uptime_ms":1260000,"data":{...}}
```

The line is sent as soon as the reading is taken, whether WiFi is up or not. Debug log lines
share the port, and the `AQM ` prefix tells them apart. If no program on the PC is reading the
port, the output is dropped and the firmware is not slowed down. Set `AQM_SERIAL_OUTPUT 0` in
`aqm_config.h` to turn it off.

On the PC (Windows, macOS or Linux), run `bridge/serial_reader.py` after
`pip install -r requirements.txt`. It finds the Pico by its USB ID and reconnects if the cable is
unplugged.

```bash
python serial_reader.py                       # print readings
```

```bash
python serial_reader.py --csv aqm.csv         # also append to a CSV (Excel-friendly)
```

Use `--port COM5` or `--port /dev/ttyACM0` to choose the port yourself, and `--logs` to also show
the debug lines. A serial port can be opened by only one program at a time, so close any serial
monitor first. `--store` writes to Supabase/SQLite as configured in `bridge/.env` (that uses the
service key, so do it on your own PC only). Readings the Pico already uploaded are not duplicated.

## Adding sensors

1. `cp drivers/template_i2c.c.example drivers/my_sensor.c` and adapt it. Each driver has an
   `init()` (return `false` if the sensor isn't found) and a `read()` that calls
   `aqm_sample_add(sample, "co2_ppm", value)` once per value.
2. Add the file to `add_executable()` in `CMakeLists.txt`.
3. Register it in the `SENSORS[]` table in `sensors.c`.

Name keys with their unit: `temp_c`, `rh_pct`, `pressure_hpa`, `co2_ppm`, `tvoc_ppb`,
`pm1_0_ugm3`, `pm2_5_ugm3`, `pm10_ugm3`, `voc_index`, `nox_index`. Values land in the `data`
JSONB column, so the database never needs changing. Add a column to the `readings_flat` view if
you want one.

The template defaults to I2C0 on GP4 (SDA) and GP5 (SCL), and several I2C sensors can share
those two pins. A UART sensor (e.g. PMS5003) follows the same pattern with `hardware/uart.h`.
If a sensor is missing at boot, the firmware skips it and tries to initialise it again every
5 minutes.

## Storage size

One row every 30 s is about 1 M rows and about 300 MB per device per year. The Supabase free
tier holds 500 MB, so `schema.sql` includes a pruning example (pg_cron). Free projects are also
paused after a week with no API activity. A monitor that uploads continuously counts as
activity.

## Optional: MQTT mode

Build with `-DAQM_UPLINK=MQTT` and pick a broker profile in `secrets.h` (local Mosquitto,
HiveMQ Cloud or AWS IoT). The Pico then publishes:

| Topic | Direction | Payload |
|---|---|---|
| `aqm/<device>/telemetry` | device → | JSON reading, QoS 1 |
| `aqm/<device>/status` | device → | `online` / `offline` (retained; `offline` is the last will) |
| `aqm/<device>/cmd/interval` | → device | seconds between samples, e.g. `60` (5–3600) |

Storing the data then needs `bridge/aqm_bridge.py` running on an always-on machine. It
subscribes to the broker and writes to Supabase (service key in `bridge/.env`) or to a local
SQLite file. It keeps a persistent session and acknowledges a message only after the row is
stored. `simulate_device.py` fakes a device for testing.

```bash
cd bridge && pip install -r requirements.txt && cp .env.example .env
```

```bash
python aqm_bridge.py
```
