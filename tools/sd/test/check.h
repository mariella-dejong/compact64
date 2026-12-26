// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A minimal check macro for the host tests of Compact64Sd.

#ifndef CHECK_H
#define CHECK_H

#include <stdio.h>

static int check_failures;
static int check_count;

#define CHECK(cond)                                                              \
    do {                                                                         \
        check_count++;                                                           \
        if (!(cond)) {                                                           \
            check_failures++;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        check_count++;                                                           \
        const long long a_ = (long long)(a), b_ = (long long)(b);                \
        if (a_ != b_) {                                                          \
            check_failures++;                                                    \
            printf("FAIL %s:%d: %s == %lld, expected %s == %lld\n", __FILE__,     \
                   __LINE__, #a, a_, #b, b_);                                    \
        }                                                                        \
    } while (0)

static int check_report(const char *name) {
    printf("%s: %d checks, %d failures\n", name, check_count, check_failures);
    return check_failures ? 1 : 0;
}

#endif
