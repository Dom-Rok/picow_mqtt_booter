#include "sample_queue.h"

static aqm_sample_t ring[AQM_QUEUE_LEN];
static unsigned head;  // index of oldest
static unsigned count;
static unsigned dropped;

void queue_push(const aqm_sample_t *s) {
    if (count == AQM_QUEUE_LEN) {
        // full: drop oldest
        head = (head + 1) % AQM_QUEUE_LEN;
        count--;
        dropped++;
    }
    ring[(head + count) % AQM_QUEUE_LEN] = *s;
    count++;
}

const aqm_sample_t *queue_peek(void) {
    return count ? &ring[head] : 0;
}

void queue_pop(void) {
    if (!count) return;
    head = (head + 1) % AQM_QUEUE_LEN;
    count--;
}

unsigned queue_count(void) { return count; }
unsigned queue_dropped(void) { return dropped; }
