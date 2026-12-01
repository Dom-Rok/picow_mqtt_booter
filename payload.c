#include <stdio.h>

#include "payload.h"
#include "time_sync.h"

#define APPEND(...)                                              \
    do {                                                         \
        int n_ = snprintf(buf + pos, len - pos, __VA_ARGS__);    \
        if (n_ < 0 || (size_t)n_ >= len - pos) return -1;        \
        pos += n_;                                               \
    } while (0)

int payload_json(char *buf, size_t len, const char *device_id, const char *boot_id,
                 const aqm_sample_t *s) {
    size_t pos = 0;
    APPEND("{\"device\":\"%s\",\"boot\":\"%s\",\"seq\":%lu,", device_id, boot_id,
           (unsigned long)s->seq);
    if (time_is_synced()) {
        APPEND("\"ts\":%llu,", (unsigned long long)time_uptime_to_unix_ms(s->uptime_ms));
    } else {
        APPEND("\"ts\":null,");
    }
    APPEND("\"uptime_ms\":%llu,\"data\":{", (unsigned long long)s->uptime_ms);
    for (unsigned i = 0; i < s->n_fields; i++) {
        APPEND("%s\"%s\":%.2f", i ? "," : "", s->fields[i].key, (double)s->fields[i].value);
    }
    APPEND("}}");
    return (int)pos;
}
