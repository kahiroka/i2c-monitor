// Tiny test framework.
#pragma once

#include <stdio.h>
#include <string.h>

extern int test_failures;
extern int test_checks;

#define CHECK(cond)                                                              \
    do {                                                                         \
        test_checks++;                                                           \
        if (!(cond)) {                                                           \
            test_failures++;                                                     \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                                      \
    do {                                                                                    \
        long long _a = (long long)(a), _b = (long long)(b);                                 \
        test_checks++;                                                                      \
        if (_a != _b) {                                                                     \
            test_failures++;                                                                \
            printf("  FAIL %s:%d: %s == %s (%lld != %lld, 0x%llx != 0x%llx)\n", __FILE__,   \
                   __LINE__, #a, #b, _a, _b, _a, _b);                                       \
        }                                                                                   \
    } while (0)

#define CHECK_STR_CONTAINS(hay, needle)                                                    \
    do {                                                                                   \
        test_checks++;                                                                     \
        if (!strstr((hay), (needle))) {                                                    \
            test_failures++;                                                               \
            printf("  FAIL %s:%d: expected \"%s\" in:\n    %s\n", __FILE__, __LINE__,     \
                   (needle), (hay));                                                       \
        }                                                                                  \
    } while (0)

typedef void (*test_fn)(void);
#define RUN(fn)                     \
    do {                            \
        printf("- %s\n", #fn);      \
        fn();                       \
    } while (0)
