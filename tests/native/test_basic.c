// Tests: JSON, capture buffer, register map.
#include "capbuf.h"
#include "json.h"
#include "regmap.h"
#include "test.h"

void test_json_parse(void) {
    const char *js = "{\"cmd\":\"SET_REGISTER\",\"id\":7,\"reg\":\"0x10\",\"nested\":{\"a\":[1,2,{\"x\":3}]},"
                     "\"seq\":[1, 0x2, \"0b11\"],\"on\":true,\"off\":false,\"neg\":-5}";
    jtok_t      t[64];
    int         n = json_parse(js, strlen(js), t, 64);
    CHECK(n > 0);
    CHECK_EQ(t[0].type, JT_OBJ);
    CHECK_EQ(t[0].size, 8);  // keys only
    int64_t v;
    int     i = json_obj_get(js, t, n, 0, "id");
    CHECK(i > 0 && json_tok_int(js, &t[i], &v) && v == 7);
    i = json_obj_get(js, t, n, 0, "reg");
    CHECK(i > 0 && json_tok_int(js, &t[i], &v) && v == 16);
    i = json_obj_get(js, t, n, 0, "neg");
    CHECK(i > 0 && json_tok_int(js, &t[i], &v) && v == -5);
    i = json_obj_get(js, t, n, 0, "cmd");
    CHECK(i > 0 && json_tok_streq(js, &t[i], "SET_REGISTER"));
    int a = json_obj_get(js, t, n, 0, "seq");
    CHECK(a > 0 && t[a].type == JT_ARR && t[a].size == 3);
    int e = json_arr_get(t, n, a, 2);
    CHECK(e > 0 && json_tok_int(js, &t[e], &v) && v == 3);
    e = json_arr_get(t, n, a, 1);
    CHECK(e > 0 && json_tok_int(js, &t[e], &v) && v == 2);
    bool b;
    i = json_obj_get(js, t, n, 0, "on");
    CHECK(i > 0 && json_tok_bool(js, &t[i], &b) && b);
    i = json_obj_get(js, t, n, 0, "off");
    CHECK(i > 0 && json_tok_bool(js, &t[i], &b) && !b);
    int o = json_obj_get(js, t, n, 0, "nested");
    CHECK(o > 0 && t[o].type == JT_OBJ && t[o].size == 1);
    int arr = json_obj_get(js, t, n, o, "a");
    CHECK(arr > 0 && t[arr].size == 3);
    CHECK_EQ(json_obj_get(js, t, n, 0, "missing"), -1);
    // key lookup must not match values
    const char *js2 = "{\"a\":\"b\",\"b\":1}";
    n               = json_parse(js2, strlen(js2), t, 64);
    i               = json_obj_get(js2, t, n, 0, "b");
    CHECK(i > 0 && json_tok_int(js2, &t[i], &v) && v == 1);
    // errors
    CHECK(json_parse("{\"a\":1", 6, t, 64) < 0);
    CHECK(json_parse("{\"a\":1]", 7, t, 64) < 0);
    CHECK_EQ(json_parse("[1,2,3,4]", 9, t, 3), JSON_ERR_NOMEM);
}

void test_json_write(void) {
    char buf[256];
    jw_t w;
    jw_init(&w, buf, sizeof(buf));
    jw_obj_begin(&w);
    jw_kint(&w, "a", -12);
    jw_kstr(&w, "s", "q\"x\n");
    jw_key(&w, "arr");
    jw_arr_begin(&w);
    jw_uint(&w, 1);
    jw_bool(&w, true);
    jw_null(&w);
    jw_arr_end(&w);
    jw_kint(&w, "min", INT64_MIN);
    jw_obj_end(&w);
    CHECK(!w.overflow);
    CHECK_EQ(strcmp(buf, "{\"a\":-12,\"s\":\"q\\\"x\\u000a\",\"arr\":[1,true,null],\"min\":-9223372036854775808}"), 0);
    jw_init(&w, buf, 8);
    jw_str(&w, "too long for buffer");
    CHECK(w.overflow);
}

void test_capbuf(void) {
    cap_event_t store[8], out[16];
    capbuf_t    cb;
    capbuf_init(&cb, store, 8);
    CHECK_EQ(capbuf_count(&cb), 0);
    cap_event_t e = {0};
    for (int i = 0; i < 8; i++) {
        e.data = (uint8_t)i;
        CHECK(capbuf_push(&cb, &e));
    }
    CHECK(!capbuf_push(&cb, &e));
    CHECK_EQ(capbuf_free(&cb), 0);
    CHECK_EQ(capbuf_pop(&cb, out, 3), 3);
    CHECK_EQ(out[0].data, 0);
    CHECK_EQ(out[2].data, 2);
    for (int i = 8; i < 11; i++) {
        e.data = (uint8_t)i;
        CHECK(capbuf_push(&cb, &e));  // wraps
    }
    CHECK_EQ(capbuf_pop(&cb, out, 16), 8);
    CHECK_EQ(out[0].data, 3);
    CHECK_EQ(out[7].data, 10);
    capbuf_push(&cb, &e);
    capbuf_clear(&cb);
    CHECK_EQ(capbuf_count(&cb), 0);
}

void test_regmap(void) {
    static regmap_t rm;
    regmap_init(&rm);
    CHECK_EQ(regmap_size(&rm, 5), 1);
    reg_t def = {0};
    def.access = REG_RW;
    def.size   = 2;
    def.value  = 0x1FFFF;  // masked to size
    CHECK(regmap_define(&rm, 0x10, &def));
    CHECK_EQ(regmap_get(&rm, 0x10)->value, 0xFFFF);
    def.size = 7;
    CHECK(!regmap_define(&rm, 0x11, &def));
    def.size = 0;
    CHECK(!regmap_define(&rm, 0x11, &def));

    // 6-byte (48-bit) registers
    def.size  = 6;
    def.value = 0xFF123456789ABCull;  // masked to 48 bits
    CHECK(regmap_define(&rm, 0x12, &def));
    CHECK_EQ(regmap_get(&rm, 0x12)->value, 0x123456789ABCull);
    CHECK_EQ(regmap_value_byte(0x123456789ABCull, 6, 0, true), 0x12);
    CHECK_EQ(regmap_value_byte(0x123456789ABCull, 6, 5, true), 0xBC);
    CHECK_EQ(regmap_value_byte(0x123456789ABCull, 6, 0, false), 0xBC);
    CHECK_EQ(regmap_value_byte(0x123456789ABCull, 6, 5, false), 0x12);
    CHECK_EQ(regmap_value_byte(0x123456789ABCull, 6, 6, true), 0);
    CHECK(regmap_write(&rm, 0x12, 0xAB0000000001ull));
    CHECK_EQ(regmap_get(&rm, 0x12)->value, 0xAB0000000001ull);
    def.size  = 5;
    def.value = 0x1122334455ull;
    CHECK(regmap_define(&rm, 0x13, &def));
    CHECK_EQ(regmap_value_byte(0x1122334455ull, 5, 0, true), 0x11);
    // 48-bit counter wraps at 2^48
    def.size  = 6;
    def.value = 0xFFFFFFFFFFFFull;
    def.flags = REGF_COUNTER;
    CHECK(regmap_define(&rm, 0x14, &def));
    CHECK_EQ(regmap_peek(&rm, 0x14, 1), 0);
    regmap_read_done(&rm, 0x14);
    CHECK_EQ(regmap_get(&rm, 0x14)->value, 0);
    def.flags = 0;
    // sequences hold full 48-bit values
    reg_t q = {0};
    q.access  = REG_RO;
    q.size    = 6;
    q.seq_len = 2;
    regmap_seq_set(&q, 0, 0xFEDCBA987654ull);
    regmap_seq_set(&q, 1, 0x000000000001ull);
    CHECK(regmap_define(&rm, 0x15, &q));
    CHECK_EQ(regmap_peek(&rm, 0x15, 0), 0xFEDCBA987654ull);
    CHECK_EQ(regmap_peek(&rm, 0x15, 1), 1);
    q.size = 2;  // shrinking the register masks the sequence too
    CHECK(regmap_define(&rm, 0x15, &q));
    CHECK_EQ(regmap_peek(&rm, 0x15, 0), 0x7654);

    // big / little endian byte order
    CHECK_EQ(regmap_value_byte(0x1234, 2, 0, true), 0x12);
    CHECK_EQ(regmap_value_byte(0x1234, 2, 1, true), 0x34);
    CHECK_EQ(regmap_value_byte(0x1234, 2, 0, false), 0x34);
    CHECK_EQ(regmap_value_byte(0x00ABCDEF, 3, 0, true), 0xAB);

    // sequence (wrapping) and hold
    reg_t s = {0};
    s.access  = REG_RO;
    s.size    = 1;
    s.seq_len = 3;
    regmap_seq_set(&s, 0, 1);
    regmap_seq_set(&s, 1, 2);
    regmap_seq_set(&s, 2, 3);
    regmap_define(&rm, 0x20, &s);
    CHECK_EQ(regmap_peek(&rm, 0x20, 0), 1);
    CHECK_EQ(regmap_peek(&rm, 0x20, 4), 2);
    regmap_read_done(&rm, 0x20);
    regmap_read_done(&rm, 0x20);
    regmap_read_done(&rm, 0x20);
    CHECK_EQ(regmap_peek(&rm, 0x20, 0), 1);
    s.flags = REGF_SEQ_HOLD;
    regmap_define(&rm, 0x21, &s);
    CHECK_EQ(regmap_peek(&rm, 0x21, 7), 3);
    for (int i = 0; i < 5; i++) regmap_read_done(&rm, 0x21);
    CHECK_EQ(regmap_peek(&rm, 0x21, 0), 3);

    // counter, clear-on-read, W1C, read-only
    reg_t c = {0};
    c.access = REG_RO;
    c.size   = 1;
    c.flags  = REGF_COUNTER;
    c.value  = 0xFE;
    regmap_define(&rm, 0x30, &c);
    CHECK_EQ(regmap_peek(&rm, 0x30, 1), 0xFF);
    CHECK_EQ(regmap_peek(&rm, 0x30, 2), 0x00);
    regmap_read_done(&rm, 0x30);
    CHECK_EQ(regmap_get(&rm, 0x30)->value, 0xFF);
    CHECK(!regmap_write(&rm, 0x30, 5));

    c.flags  = REGF_CLEAR_ON_READ;
    c.value  = 0x55;
    c.access = REG_RW;
    regmap_define(&rm, 0x31, &c);
    CHECK_EQ(regmap_peek(&rm, 0x31, 0), 0x55);
    CHECK_EQ(regmap_peek(&rm, 0x31, 1), 0);
    regmap_read_done(&rm, 0x31);
    CHECK_EQ(regmap_get(&rm, 0x31)->value, 0);

    c.flags = REGF_W1C;
    c.value = 0xF0;
    regmap_define(&rm, 0x32, &c);
    CHECK(regmap_write(&rm, 0x32, 0x30));
    CHECK_EQ(regmap_get(&rm, 0x32)->value, 0xC0);

    // reset values
    def.size        = 1;
    def.value       = 7;
    def.reset_value = 9;
    regmap_define(&rm, 0x40, &def);
    regmap_reset_values(&rm);
    CHECK_EQ(regmap_get(&rm, 0x40)->value, 9);
    regmap_undefine(&rm, 0x40);
    CHECK_EQ(regmap_get(&rm, 0x40)->access, REG_UNMAPPED);
}
