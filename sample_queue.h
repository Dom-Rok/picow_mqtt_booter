#ifndef AQM_SAMPLE_QUEUE_H_
#define AQM_SAMPLE_QUEUE_H_

#include <stdbool.h>

#include "sample.h"

// Fixed-size FIFO of samples waiting to be published.
// When full, the oldest sample is overwritten (newest data wins).

void queue_push(const aqm_sample_t *s);
// Oldest sample, or NULL if empty. Stays in the queue until queue_pop().
const aqm_sample_t *queue_peek(void);
void queue_pop(void);
// i-th oldest sample (0 = oldest), or NULL if i >= count.
const aqm_sample_t *queue_at(unsigned i);
// Remove samples from the front up to and including `seq` (seq numbers only
// grow, so this is safe even if the queue overflowed while uploading).
void queue_pop_through(uint32_t seq);
unsigned queue_count(void);
unsigned queue_dropped(void);

#endif
