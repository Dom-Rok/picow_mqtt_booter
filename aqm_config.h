#ifndef AQM_CONFIG_H_
#define AQM_CONFIG_H_

// ---------------------------------------------------------------------------
// Air-quality monitor configuration.
// Anything here can be overridden from CMake, e.g. -DAQM_DEVICE_ID=aqm-kitchen
// ---------------------------------------------------------------------------

// Unique name of this monitor. Used in MQTT topics and as the MQTT client id.
#ifndef AQM_DEVICE_ID
#define AQM_DEVICE_ID "aqm-01"
#endif

// How often all sensors are read (seconds). Can be changed at runtime by
// publishing e.g. "60" to aqm/<device>/cmd/interval (MQTT uplink only).
#ifndef AQM_SAMPLE_INTERVAL_S
#define AQM_SAMPLE_INTERVAL_S 30
#endif

// Readings are queued in RAM and only removed once the broker acknowledged
// them (QoS 1). If WiFi / broker is down they pile up here.
// 240 samples * 30 s = 2 hours of offline buffering (~45 KB RAM).
#ifndef AQM_QUEUE_LEN
#define AQM_QUEUE_LEN 240
#endif

// Max number of values a single sample can hold (sum over all sensors).
#ifndef AQM_MAX_FIELDS
#define AQM_MAX_FIELDS 20
#endif

// --- Supabase uplink ---------------------------------------------------
// Max readings per HTTPS request (a backlog after an outage is sent in
// batches of this size).
#ifndef AQM_UPLOAD_BATCH
#define AQM_UPLOAD_BATCH 20
#endif
// Minimum seconds between uploads. 0 = upload every reading right away.
// E.g. 300 -> one request every 5 min carrying 10 readings: fewer TLS
// handshakes, less power, same data.
#ifndef AQM_UPLOAD_INTERVAL_S
#define AQM_UPLOAD_INTERVAL_S 0
#endif

// --- MQTT uplink (-DAQM_UPLINK=MQTT) ---------------------------------------
// MQTT topic root. Final topics:
//   <root>/<device>/telemetry       sensor readings (JSON, QoS 1)
//   <root>/<device>/status          "online" / "offline" (retained, LWT)
//   <root>/<device>/cmd/interval    write a number of seconds to change rate
#ifndef AQM_TOPIC_ROOT
#define AQM_TOPIC_ROOT "aqm"
#endif

#ifndef AQM_MQTT_KEEPALIVE_S
#define AQM_MQTT_KEEPALIVE_S 60
#endif

// Server addresses, keys and passwords live in secrets.h
// (git-ignored, copy secrets_example.h).

// Also print every reading on the USB serial port as one line:
//   AQM {"device":"aqm-01",...,"data":{...}}
// Debug logs share the port; the prefix tells them apart.
#ifndef AQM_SERIAL_OUTPUT
#define AQM_SERIAL_OUTPUT 1
#endif
#ifndef AQM_SERIAL_PREFIX
#define AQM_SERIAL_PREFIX "AQM "
#endif

// NTP server used to timestamp readings.
#ifndef AQM_NTP_SERVER
#define AQM_NTP_SERVER "pool.ntp.org"
#endif

#endif
