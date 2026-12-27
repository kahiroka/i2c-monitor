#include "regmap.h"

#include <string.h>

void regmap_init(regmap_t *rm) {
    memset(rm, 0, sizeof(*rm));
    for (int i = 0; i < REGMAP_NREGS; i++) rm->regs[i].size = 1;
}

void regmap_reset_values(regmap_t *rm) {
    for (int i = 0; i < REGMAP_NREGS; i++) {
        rm->regs[i].value   = rm->regs[i].reset_value;
        rm->regs[i].seq_pos = 0;
    }
}

reg_t *regmap_get(regmap_t *rm, uint8_t reg) { return &rm->regs[reg]; }

bool regmap_define(regmap_t *rm, uint8_t reg, const reg_t *def) {
    if (def->size < 1 || def->size > REG_SIZE_MAX) return false;
    if (def->access > REG_RW) return false;
    if (def->seq_len > REG_SEQ_MAX) return false;
    reg_t *r = &rm->regs[reg];
    *r = *def;
    reg_val_t m = regmap_size_mask(r->size);
    r->value &= m;
    r->reset_value &= m;
    r->flags &= REGF_ALL;
    for (int i = 0; i < r->seq_len; i++) regmap_seq_set(r, i, regmap_seq_get(r, i) & m);
    if (r->seq_pos >= r->seq_len) r->seq_pos = 0;
    return true;
}

void regmap_undefine(regmap_t *rm, uint8_t reg) {
    memset(&rm->regs[reg], 0, sizeof(reg_t));
    rm->regs[reg].size = 1;
}

uint8_t regmap_size(const regmap_t *rm, uint8_t reg) {
    const reg_t *r = &rm->regs[reg];
    return r->access == REG_UNMAPPED ? 1 : r->size;
}

reg_val_t regmap_peek(const regmap_t *rm, uint8_t reg, uint16_t pass) {
    const reg_t *r = &rm->regs[reg];
    reg_val_t    m = regmap_size_mask(r->size);
    if (r->seq_len) {
        uint32_t idx = (uint32_t)r->seq_pos + pass;
        if (r->flags & REGF_SEQ_HOLD) {
            if (idx >= r->seq_len) idx = r->seq_len - 1u;
        } else {
            idx %= r->seq_len;
        }
        return regmap_seq_get(r, (int)idx);
    }
    if (pass == 0) return r->value;
    if (r->flags & REGF_CLEAR_ON_READ) return 0;
    if (r->flags & REGF_COUNTER) return (r->value + pass) & m;
    return r->value;
}

void regmap_read_done(regmap_t *rm, uint8_t reg) {
    reg_t   *r = &rm->regs[reg];
    reg_val_t m = regmap_size_mask(r->size);
    if (r->seq_len) {
        if (r->flags & REGF_SEQ_HOLD) {
            if (r->seq_pos + 1u < r->seq_len) r->seq_pos++;
        } else {
            r->seq_pos = (uint8_t)((r->seq_pos + 1u) % r->seq_len);
        }
    }
    if (r->flags & REGF_CLEAR_ON_READ) r->value = 0;
    else if (r->flags & REGF_COUNTER) r->value = (r->value + 1u) & m;
}

bool regmap_write(regmap_t *rm, uint8_t reg, reg_val_t value) {
    reg_t *r = &rm->regs[reg];
    if (!REG_WRITABLE(r->access)) return false;
    reg_val_t m = regmap_size_mask(r->size);
    value &= m;
    if (r->flags & REGF_W1C) r->value &= ~value;
    else r->value = value;
    return true;
}

uint8_t regmap_value_byte(reg_val_t value, uint8_t size, uint8_t idx, bool big_endian) {
    if (idx >= size) return 0;
    unsigned shift = big_endian ? 8u * (unsigned)(size - 1u - idx) : 8u * idx;
    return (uint8_t)(value >> shift);
}
