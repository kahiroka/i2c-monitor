#include "json.h"

#include <string.h>

#define JSON_MAX_DEPTH 16

static int new_tok(jtok_t *toks, int ntoks, int *n, uint8_t type, int start, int end) {
    if (*n >= ntoks) return -1;
    int i        = (*n)++;
    toks[i].type = type;
    toks[i].start = start;
    toks[i].end  = end;
    toks[i].size = 0;
    return i;
}

int json_parse(const char *js, size_t len, jtok_t *toks, int ntoks) {
    int  n = 0;
    int  stack[JSON_MAX_DEPTH];
    int  depth = 0;
    bool expect_value = true;  // a value may start here
    for (size_t p = 0; p < len; p++) {
        char c = js[p];
        switch (c) {
        case ' ': case '\t': case '\r': case '\n':
            break;
        case '{':
        case '[': {
            if (!expect_value || depth >= JSON_MAX_DEPTH) return JSON_ERR_INVAL;
            int i = new_tok(toks, ntoks, &n, c == '{' ? JT_OBJ : JT_ARR, (int)p, -1);
            if (i < 0) return JSON_ERR_NOMEM;
            if (depth && toks[stack[depth - 1]].type == JT_ARR) toks[stack[depth - 1]].size++;
            stack[depth++] = i;
            break;
        }
        case '}':
        case ']': {
            if (!depth) return JSON_ERR_INVAL;
            jtok_t *t = &toks[stack[depth - 1]];
            if (t->type != (c == '}' ? JT_OBJ : JT_ARR)) return JSON_ERR_INVAL;
            t->end = (int)p + 1;
            depth--;
            expect_value = false;
            break;
        }
        case ':':
        case ',':
            expect_value = true;
            break;
        case '"': {
            size_t s = ++p;
            for (; p < len && js[p] != '"'; p++)
                if (js[p] == '\\') p++;
            if (p >= len) return JSON_ERR_INVAL;
            if (new_tok(toks, ntoks, &n, JT_STR, (int)s, (int)p) < 0) return JSON_ERR_NOMEM;
            // Object keys are counted in the object's size; values after ':' are not.
            if (depth) {
                jtok_t *parent = &toks[stack[depth - 1]];
                if (parent->type == JT_ARR) parent->size++;
                else {
                    // key if the next non-space char is ':'
                    size_t q = p + 1;
                    while (q < len && (js[q] == ' ' || js[q] == '\t' || js[q] == '\r' || js[q] == '\n')) q++;
                    if (q < len && js[q] == ':') parent->size++;
                }
            }
            expect_value = false;
            break;
        }
        default: {
            if (!((c >= '0' && c <= '9') || c == '-' || c == 't' || c == 'f' || c == 'n'))
                return JSON_ERR_INVAL;
            size_t s = p;
            for (; p < len; p++) {
                char d = js[p];
                if (d == ',' || d == ']' || d == '}' || d == ' ' || d == '\t' || d == '\r' || d == '\n' ||
                    d == ':')
                    break;
            }
            if (new_tok(toks, ntoks, &n, JT_PRIM, (int)s, (int)p) < 0) return JSON_ERR_NOMEM;
            if (depth && toks[stack[depth - 1]].type == JT_ARR) toks[stack[depth - 1]].size++;
            p--;
            expect_value = false;
            break;
        }
        }
    }
    if (depth) return JSON_ERR_INVAL;
    return n;
}

int json_skip(const jtok_t *t, int ntok, int i) {
    int end = t[i].end;
    int j   = i + 1;
    if (t[i].type == JT_OBJ || t[i].type == JT_ARR)
        while (j < ntok && t[j].start < end) j++;
    return j;
}

bool json_tok_streq(const char *js, const jtok_t *t, const char *s) {
    size_t n = strlen(s);
    return t->type == JT_STR && (size_t)(t->end - t->start) == n && memcmp(js + t->start, s, n) == 0;
}

int json_obj_get(const char *js, const jtok_t *t, int ntok, int obj, const char *key) {
    if (obj < 0 || obj >= ntok || t[obj].type != JT_OBJ) return -1;
    int i = obj + 1;
    for (int k = 0; k < t[obj].size && i < ntok; k++) {
        int v = i + 1;
        if (v >= ntok) return -1;
        if (json_tok_streq(js, &t[i], key)) return v;
        i = json_skip(t, ntok, v);
    }
    return -1;
}

int json_arr_get(const jtok_t *t, int ntok, int arr, int idx) {
    if (arr < 0 || arr >= ntok || t[arr].type != JT_ARR || idx >= t[arr].size) return -1;
    int i = arr + 1;
    for (int k = 0; k < idx; k++) i = json_skip(t, ntok, i);
    return i < ntok ? i : -1;
}

static bool parse_int(const char *s, int len, int64_t *out) {
    if (len <= 0) return false;
    bool neg = false;
    int  i   = 0;
    if (s[0] == '-') {
        neg = true;
        i   = 1;
    }
    int base = 10;
    if (len - i > 2 && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
        base = 16;
        i += 2;
    } else if (len - i > 2 && s[i] == '0' && (s[i + 1] == 'b' || s[i + 1] == 'B')) {
        base = 2;
        i += 2;
    }
    if (i >= len) return false;
    uint64_t v = 0;
    for (; i < len; i++) {
        char c = s[i];
        int  d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else if (c == '_') continue;
        else return false;
        if (d >= base) return false;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    *out = neg ? -(int64_t)v : (int64_t)v;
    return true;
}

bool json_tok_int(const char *js, const jtok_t *t, int64_t *out) {
    if (t->type != JT_PRIM && t->type != JT_STR) return false;
    return parse_int(js + t->start, t->end - t->start, out);
}

bool json_tok_bool(const char *js, const jtok_t *t, bool *out) {
    if (t->type != JT_PRIM) return false;
    int len = t->end - t->start;
    if (len == 4 && memcmp(js + t->start, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (len == 5 && memcmp(js + t->start, "false", 5) == 0) {
        *out = false;
        return true;
    }
    int64_t v;
    if (parse_int(js + t->start, len, &v)) {
        *out = v != 0;
        return true;
    }
    return false;
}

int json_tok_str(const char *js, const jtok_t *t, char *buf, size_t n) {
    if (t->type != JT_STR && t->type != JT_PRIM) return -1;
    size_t len = (size_t)(t->end - t->start);
    if (len + 1 > n) return -1;
    memcpy(buf, js + t->start, len);
    buf[len] = 0;
    return (int)len;
}

// --------------------------------------------------------------- writer ----

static void put(jw_t *w, const char *s, size_t n) {
    if (w->len + n + 1 > w->cap && w->flush && w->len) {
        w->flush(w->buf, w->len);
        w->len = 0;
    }
    if (w->len + n + 1 > w->cap) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = 0;
}

static void putc_(jw_t *w, char c) { put(w, &c, 1); }

static void sep(jw_t *w) {
    if (w->comma) putc_(w, ',');
    w->comma = true;
}

void jw_init(jw_t *w, char *buf, size_t cap) {
    w->buf      = buf;
    w->cap      = cap;
    w->len      = 0;
    w->comma    = false;
    w->overflow = false;
    w->flush    = NULL;
    if (cap) buf[0] = 0;
}

void jw_raw(jw_t *w, const char *s) { put(w, s, strlen(s)); }

void jw_obj_begin(jw_t *w) {
    sep(w);
    putc_(w, '{');
    w->comma = false;
}
void jw_obj_end(jw_t *w) {
    putc_(w, '}');
    w->comma = true;
}
void jw_arr_begin(jw_t *w) {
    sep(w);
    putc_(w, '[');
    w->comma = false;
}
void jw_arr_end(jw_t *w) {
    putc_(w, ']');
    w->comma = true;
}

static void put_escaped(jw_t *w, const char *s) {
    putc_(w, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            putc_(w, '\\');
            putc_(w, (char)c);
        } else if (c < 0x20 || c >= 0x7F) {
            static const char hex[] = "0123456789abcdef";
            char              e[6]  = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            put(w, e, 6);
        } else {
            putc_(w, (char)c);
        }
    }
    putc_(w, '"');
}

void jw_key(jw_t *w, const char *key) {
    sep(w);
    put_escaped(w, key);
    putc_(w, ':');
    w->comma = false;
}

void jw_uint(jw_t *w, uint64_t v) {
    char tmp[24];
    int  i = sizeof(tmp);
    do {
        tmp[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    sep(w);
    put(w, tmp + i, sizeof(tmp) - (size_t)i);
}

void jw_int(jw_t *w, int64_t v) {
    if (v < 0) {
        sep(w);
        putc_(w, '-');
        w->comma = false;
        jw_uint(w, (uint64_t)(-(v + 1)) + 1u);
    } else {
        jw_uint(w, (uint64_t)v);
    }
}

void jw_bool(jw_t *w, bool v) {
    sep(w);
    if (v) put(w, "true", 4);
    else put(w, "false", 5);
}

void jw_str(jw_t *w, const char *s) {
    sep(w);
    put_escaped(w, s);
}

void jw_null(jw_t *w) {
    sep(w);
    put(w, "null", 4);
}

void jw_kint(jw_t *w, const char *k, int64_t v) {
    jw_key(w, k);
    jw_int(w, v);
}
void jw_kuint(jw_t *w, const char *k, uint64_t v) {
    jw_key(w, k);
    jw_uint(w, v);
}
void jw_kbool(jw_t *w, const char *k, bool v) {
    jw_key(w, k);
    jw_bool(w, v);
}
void jw_kstr(jw_t *w, const char *k, const char *s) {
    jw_key(w, k);
    jw_str(w, s);
}
