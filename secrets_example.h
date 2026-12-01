#ifndef AQM_SECRETS_H_
#define AQM_SECRETS_H_

// Copy this file to secrets.h (git-ignored) and fill it in.
// WiFi SSID/password are passed to CMake (-DWIFI_SSID=... -DWIFI_PASSWORD=...).

// ===========================================================================
// Supabase uplink (default, -DAQM_UPLINK=SUPABASE)
// ===========================================================================
// Supabase dashboard -> Project Settings -> API (or "API Keys"):
//   SUPABASE_HOST  the project URL without https://
//   SUPABASE_KEY   the *publishable* key (sb_publishable_...) or, on older
//                  projects, the "anon" key (eyJ...).
//                  NEVER the secret / service_role key: anything in the
//                  firmware can be read back out of the chip.
#define SUPABASE_HOST "xxxxxxxxxxxxxxxxxxxx.supabase.co"
#define SUPABASE_KEY  "sb_publishable_xxxxxxxxxxxxxxxxxxxxxxxx"

// Per-device secret. The database only accepts rows for AQM_DEVICE_ID when
// this token matches its entry in the device_tokens table (see
// supabase/schema.sql). Generate one, e.g.:  openssl rand -hex 24
#define AQM_DEVICE_TOKEN "change-me-to-a-long-random-string"

// ===========================================================================
// MQTT uplink (-DAQM_UPLINK=MQTT) — pick ONE broker profile
// ===========================================================================
#define BROKER_LOCAL_MOSQUITTO
// #define BROKER_HIVEMQ_CLOUD
// #define BROKER_AWS_IOT

#ifdef BROKER_LOCAL_MOSQUITTO
#define MQTT_TLS 0
#define MQTT_SERVER_HOST "192.168.1.10"   // IP or hostname of the broker
#define MQTT_SERVER_PORT 1883
// #define AQM_MQTT_USER "aqm"
// #define AQM_MQTT_PASS "secret"
#endif

// HiveMQ Cloud / EMQX Cloud / any TLS broker with user+password.
// CRYPTO_CA: root CA of the broker's certificate. HiveMQ Cloud uses Let's
// Encrypt, so CA_ISRG_ROOT_X1 from supabase_ca.h works:
//   #include "supabase_ca.h"
//   #define CRYPTO_CA CA_ISRG_ROOT_X1
#ifdef BROKER_HIVEMQ_CLOUD
#define MQTT_TLS 1
#define MQTT_SERVER_HOST "xxxxxxxx.s1.eu.hivemq.cloud"
#define MQTT_SERVER_PORT 8883
#define AQM_MQTT_USER "aqm"
#define AQM_MQTT_PASS "secret"
#include "supabase_ca.h"
#define CRYPTO_CA CA_ISRG_ROOT_X1
#endif

// AWS IoT Core (mutual TLS: CA + device certificate + private key).
#ifdef BROKER_AWS_IOT
#define MQTT_TLS 1
#define MQTT_SERVER_HOST "example-ats.iot.us-east-1.amazonaws.com"
#define MQTT_SERVER_PORT 8883
#define CRYPTO_CA \
"-----BEGIN CERTIFICATE-----\n" \
"-----END CERTIFICATE-----\n"
#define CRYPTO_CERT \
"-----BEGIN CERTIFICATE-----\n" \
"-----END CERTIFICATE-----\n"
#define CRYPTO_KEY \
"-----BEGIN RSA PRIVATE KEY-----\n" \
"-----END RSA PRIVATE KEY-----\n"
#endif

#endif
