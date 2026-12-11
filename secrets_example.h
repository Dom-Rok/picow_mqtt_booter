#ifndef AQM_SECRETS_H_
#define AQM_SECRETS_H_

// Copy this file to secrets.h (git-ignored) and fill it in.
// WiFi SSID/password are passed to CMake (-DWIFI_SSID=... -DWIFI_PASSWORD=...).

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

#endif
