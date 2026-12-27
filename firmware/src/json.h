// Minimal JSON tokenizer (jsmn-style, no allocation) and writer.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { JT_UNDEF = 0, JT_OBJ, JT_ARR, JT_STR, JT_PRIM } jtype_t;

typedef struct {
    uint8_t type;   // jtype_t
    int     start;  // offset of first char (strings: after the quote)
    int     end;    // offset after last char (strings: at the closing quote)
    int     size;   // objects: number of keys, arrays: number of elements
} jtok_t;

#define JSON_ERR_NOMEM -1
#define JSON_ERR_INVAL -2

// Returns the number of tokens, or a negative error.
int json_parse(const char *js, size_t len, jtok_t *toks, int ntoks);
// Index of the token following the subtree rooted at token i.
int json_skip(const jtok_t *t, int ntok, int i);
// Value token for `key` in object token `obj`, or -1.
int json_obj_get(const char *js, const jtok_t *t, int ntok, int obj, const char *key);
// Child `idx` of array token `arr`, or -1.
int json_arr_get(const jtok_t *t, int ntok, int arr, int idx);

bool json_tok_streq(const char *js, const jtok_t *t, const char *s);
bool json_tok_int(const char *js, const jtok_t *t, int64_t *out);  // number, or "0x.." / "0b.." / "123" string
bool json_tok_bool(const char *js, const jtok_t *t, bool *out);
int  json_tok_str(const char *js, const jtok_t *t, char *buf, size_t n);  // copies raw string, returns length or -1

// --------------------------------------------------------------- writer ----
typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    bool   comma;
    bool   overflow;
    void (*flush)(const char *buf, size_t len);  // optional: called when the buffer fills
} jw_t;

void jw_init(jw_t *w, char *buf, size_t cap);
void jw_raw(jw_t *w, const char *s);  // no separator handling
void jw_obj_begin(jw_t *w);
void jw_obj_end(jw_t *w);
void jw_arr_begin(jw_t *w);
void jw_arr_end(jw_t *w);
void jw_key(jw_t *w, const char *key);
void jw_int(jw_t *w, int64_t v);
void jw_uint(jw_t *w, uint64_t v);
void jw_bool(jw_t *w, bool v);
void jw_str(jw_t *w, const char *s);
void jw_null(jw_t *w);
// key + value helpers
void jw_kint(jw_t *w, const char *k, int64_t v);
void jw_kuint(jw_t *w, const char *k, uint64_t v);
void jw_kbool(jw_t *w, const char *k, bool v);
void jw_kstr(jw_t *w, const char *k, const char *s);
