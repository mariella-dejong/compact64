// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SDK's panic() and the C library's __assert_func(): the program stops.
// In a file of their own: the linker's --wrap (usb_host.cpp) only sees calls
// from other files.

#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

#define EXIT_PANIC 42

void __attribute__((noreturn)) panic(const char *format, ...);
void __attribute__((noreturn)) __assert_func(const char *file, int line, const char *func, const char *expr);

void panic(const char *format, ...) {
    va_list args;
    va_start(args, format);
    printf("  panic: ");
    vprintf(format, args);
    printf("\n");
    va_end(args);
    fflush(stdout);
    _exit(EXIT_PANIC);
}

void __assert_func(const char *file, int line, const char *func, const char *expr) {
    printf("  assert: %s:%d %s: %s\n", file, line, func, expr);
    fflush(stdout);
    _exit(EXIT_PANIC);
}
