#ifndef AQM_UPLINK_H_
#define AQM_UPLINK_H_

#include <stdbool.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// An uplink drains the sample queue to some server. Exactly one is compiled
// in, chosen with -DAQM_UPLINK=SUPABASE (default) or -DAQM_UPLINK=MQTT.
//
//   uplink_supabase.c  HTTPS POST straight into the Supabase `readings` table
//   uplink_mqtt.c      MQTT QoS 1 to a broker (+ bridge/aqm_bridge.py)
//
// Contract: a sample may only be removed from the queue once the server has
// confirmed it is stored. Everything runs from the main loop (lwIP poll mode).
// ---------------------------------------------------------------------------

void uplink_init(const char *boot_id);

// Called every main-loop iteration. `wifi_up` false means the link is down:
// the uplink must abort any connection and wait.
void uplink_step(bool wifi_up);

// True while a TLS handshake is in progress. On an RP2040 the public-key
// maths can block for a few seconds, so main.c pauses the watchdog meanwhile.
bool uplink_handshaking(void);

// True if the last attempt to reach the server succeeded (drives the LED).
bool uplink_healthy(void);

uint32_t uplink_sent_count(void);
const char *uplink_name(void);

// Provided by main.c (used by the MQTT `cmd/interval` topic).
void aqm_set_interval(uint32_t seconds);

#endif
