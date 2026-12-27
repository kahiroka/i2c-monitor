// I2C monitor engine: decodes the word stream of the i2c_monitor PIO program
// into protocol events (START/Sr/STOP/address/data with ACK state and errors).
#pragma once

#include "i2cmon_types.h"

// Monitor PIO word format (see i2c_monitor.pio)
#define MON_W_EVENT   0x80000000u
#define MON_W_IS_STOP 0x00000001u
static inline bool    mon_word_is_event(uint32_t w) { return (w & MON_W_EVENT) != 0; }
static inline bool    mon_word_is_stop(uint32_t w) { return (w & MON_W_IS_STOP) != 0; }
static inline uint8_t mon_word_bitcount(uint32_t w) { return (uint8_t)((~(w >> 1)) & 0xFu); }
static inline uint8_t mon_word_data(uint32_t w) { return (uint8_t)(w >> 1); }
static inline bool    mon_word_nack(uint32_t w) { return (w & 1u) != 0; }

// Helpers to build words (tests / simulation)
static inline uint32_t mon_mk_byte(uint8_t data, bool nack) { return ((uint32_t)data << 1) | (nack ? 1u : 0u); }
static inline uint32_t mon_mk_event(bool stop, uint8_t x) { return ((~(uint32_t)x) << 1) | (stop ? 1u : 0u); }

typedef enum {
    MS_UNSYNC = 0,  // no STOP/START seen yet: data ignored
    MS_IDLE,        // bus free
    MS_ADDR,        // after START, expecting an address byte
    MS_DATA,        // in a transaction
    MS_DEAD,        // after a NACK: expecting STOP or repeated START
} mon_state_t;

typedef struct {
    mon_state_t st;
    uint8_t     addr;
    bool        rd;
    bool        own;
    bool        gcall;
    bool        unexpected_reported;
    uint8_t     pending_flags;  // flags to attach to the next byte (e.g. EVF_STRETCH)
    uint16_t    byte_idx;

    void (*emit)(void *ctx, const cap_event_t *ev);
    bool (*is_own)(void *ctx);  // the emulator accepted the current address phase
    void *ctx;
} mon_t;

void mon_init(mon_t *m);
void mon_reset(mon_t *m);  // back to unsynchronised
void mon_feed(mon_t *m, uint32_t word, uint64_t ts);
void mon_flag_stretch(mon_t *m);
