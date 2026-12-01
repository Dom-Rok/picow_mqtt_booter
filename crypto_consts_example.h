#ifndef CRYPTO_CONSTS_H_
#define CRYPTO_CONSTS_H_

// Broker connection settings. Copy this file to crypto_consts.h (git-ignored)
// and enable exactly ONE of the profiles below.

#define BROKER_LOCAL_MOSQUITTO
// #define BROKER_HIVEMQ_CLOUD
// #define BROKER_AWS_IOT

// ---------------------------------------------------------------------------
// Plain MQTT on your LAN (Mosquitto on a Raspberry Pi / NAS / PC, Home
// Assistant's broker add-on...). Simplest way to start.
// ---------------------------------------------------------------------------
#ifdef BROKER_LOCAL_MOSQUITTO
#define MQTT_TLS 0
#define MQTT_SERVER_HOST "192.168.1.10"   // IP or hostname of the broker
#define MQTT_SERVER_PORT 1883
// #define AQM_MQTT_USER "aqm"
// #define AQM_MQTT_PASS "secret"
#endif

// ---------------------------------------------------------------------------
// HiveMQ Cloud (free tier) / EMQX Cloud / any TLS broker with user+password.
// CRYPTO_CA is the root CA of the broker's certificate. HiveMQ Cloud uses
// Let's Encrypt -> "ISRG Root X1" (https://letsencrypt.org/certs/isrgrootx1.pem).
// ---------------------------------------------------------------------------
#ifdef BROKER_HIVEMQ_CLOUD
#define MQTT_TLS 1
#define MQTT_SERVER_HOST "xxxxxxxx.s1.eu.hivemq.cloud"
#define MQTT_SERVER_PORT 8883
#define AQM_MQTT_USER "aqm"
#define AQM_MQTT_PASS "secret"
#define CRYPTO_CA \
"-----BEGIN CERTIFICATE-----\n" \
"...paste ISRG Root X1 here, one line per string...\n" \
"-----END CERTIFICATE-----\n"
#endif

// ---------------------------------------------------------------------------
// AWS IoT Core (mutual TLS: CA + device certificate + private key).
// ---------------------------------------------------------------------------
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
