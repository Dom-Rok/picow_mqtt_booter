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
unsigned queue_count(void);
unsigned queue_dropped(void);

#endif
