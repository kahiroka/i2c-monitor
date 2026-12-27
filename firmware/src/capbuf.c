#include "capbuf.h"

#define LOAD_ACQ(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE_REL(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

void capbuf_init(capbuf_t *cb, cap_event_t *storage, uint32_t size_pow2) {
    cb->buf  = storage;
    cb->mask = size_pow2 - 1u;
    cb->head = 0;
    cb->tail = 0;
}

uint32_t capbuf_size(const capbuf_t *cb) { return cb->mask + 1u; }

uint32_t capbuf_count(const capbuf_t *cb) {
    return LOAD_ACQ(&cb->head) - LOAD_ACQ(&cb->tail);
}

uint32_t capbuf_free(const capbuf_t *cb) { return capbuf_size(cb) - capbuf_count(cb); }

bool capbuf_push(capbuf_t *cb, const cap_event_t *ev) {
    uint32_t head = cb->head;  // own index
    uint32_t tail = LOAD_ACQ(&cb->tail);
    if (head - tail > cb->mask) return false;  // full
    cb->buf[head & cb->mask] = *ev;
    STORE_REL(&cb->head, head + 1u);
    return true;
}

uint32_t capbuf_pop(capbuf_t *cb, cap_event_t *out, uint32_t max) {
    uint32_t tail  = cb->tail;  // own index
    uint32_t head  = LOAD_ACQ(&cb->head);
    uint32_t avail = head - tail;
    if (avail > max) avail = max;
    for (uint32_t i = 0; i < avail; i++) out[i] = cb->buf[(tail + i) & cb->mask];
    STORE_REL(&cb->tail, tail + avail);
    return avail;
}

void capbuf_clear(capbuf_t *cb) { STORE_REL(&cb->tail, LOAD_ACQ(&cb->head)); }
