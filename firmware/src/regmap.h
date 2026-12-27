// Register map manager: 256 registers addressed by an 8-bit register pointer.
#pragma once

#include "i2cmon_types.h"

#define REGMAP_NREGS 256
#define REG_SEQ_MAX  16

typedef enum {
    REG_UNMAPPED = 0,
    REG_RO       = 1,
    REG_WO       = 2,
    REG_RW       = 3,
} reg_access_t;

#define REG_READABLE(a) (((a) & REG_RO) != 0)
#define REG_WRITABLE(a) (((a) & REG_WO) != 0)

// Register behaviour flags (dynamic responses without custom firmware)
#define REGF_COUNTER       0x01  // value increments after every read
#define REGF_CLEAR_ON_READ 0x02  // value is cleared after every read
#define REGF_W1C           0x04  // writing a 1 bit clears that bit
#define REGF_SEQ_HOLD      0x08  // read sequence holds at its last value instead of wrapping
#define REGF_ALL           0x0F

typedef struct {
    reg_val_t value;        // current value
    reg_val_t reset_value;  // value restored by a register reset / general-call reset
    uint8_t  access;       // reg_access_t
    uint8_t  size;         // bytes, 1..REG_SIZE_MAX
    uint8_t  flags;        // REGF_*
    uint8_t  seq_len;      // >0: reads return the sequence values in turn
    uint8_t  seq_pos;
    uint8_t  _pad[3];
    // Read sequence, packed REG_SIZE_MAX bytes per value (little endian) to
    // save RAM: use regmap_seq_get / regmap_seq_set.
    uint8_t seq[REG_SEQ_MAX][REG_SIZE_MAX];
} reg_t;

static inline reg_val_t regmap_seq_get(const reg_t *r, int i) {
    reg_val_t v = 0;
    for (int k = REG_SIZE_MAX - 1; k >= 0; k--) v = (v << 8) | r->seq[i][k];
    return v;
}

static inline void regmap_seq_set(reg_t *r, int i, reg_val_t v) {
    for (int k = 0; k < REG_SIZE_MAX; k++, v >>= 8) r->seq[i][k] = (uint8_t)v;
}

typedef struct {
    reg_t regs[REGMAP_NREGS];
} regmap_t;

void   regmap_init(regmap_t *rm);          // all registers unmapped
void   regmap_reset_values(regmap_t *rm);  // value = reset_value, sequences rewound
reg_t *regmap_get(regmap_t *rm, uint8_t reg);
bool   regmap_define(regmap_t *rm, uint8_t reg, const reg_t *def);  // validates size/access
void   regmap_undefine(regmap_t *rm, uint8_t reg);
uint8_t regmap_size(const regmap_t *rm, uint8_t reg);  // 1 for unmapped registers

// Value a read would return. `pass` = number of earlier complete reads of the
// same register within the current transaction (no side effects are applied).
reg_val_t regmap_peek(const regmap_t *rm, uint8_t reg, uint16_t pass);

// Apply read side effects (sequence advance, counter, clear-on-read).
void regmap_read_done(regmap_t *rm, uint8_t reg);

// Store a value written by the controller, honouring access and W1C.
// Returns false if the register is not writable.
bool regmap_write(regmap_t *rm, uint8_t reg, reg_val_t value);

// Byte `idx` (0 = first on the wire) of a `size`-byte value.
uint8_t regmap_value_byte(reg_val_t value, uint8_t size, uint8_t idx, bool big_endian);

static inline reg_val_t regmap_size_mask(uint8_t size) {
    if (size > REG_SIZE_MAX) size = REG_SIZE_MAX;
    return ((reg_val_t)1 << (8u * size)) - 1u;
}
