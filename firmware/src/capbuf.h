// Lock-free single-producer / single-consumer circular buffer of capture
// events. Core 0 (I2C engine) produces, core 1 (USB) consumes.
#pragma once

#include "i2cmon_types.h"

typedef struct {
    cap_event_t      *buf;
    uint32_t          mask;  // size - 1, size is a power of two
    volatile uint32_t head;  // written by the producer only
    volatile uint32_t tail;  // written by the consumer only
} capbuf_t;

void     capbuf_init(capbuf_t *cb, cap_event_t *storage, uint32_t size_pow2);
uint32_t capbuf_size(const capbuf_t *cb);
uint32_t capbuf_count(const capbuf_t *cb);
uint32_t capbuf_free(const capbuf_t *cb);

// Producer side.
bool capbuf_push(capbuf_t *cb, const cap_event_t *ev);

// Consumer side.
uint32_t capbuf_pop(capbuf_t *cb, cap_event_t *out, uint32_t max);
void     capbuf_clear(capbuf_t *cb);
