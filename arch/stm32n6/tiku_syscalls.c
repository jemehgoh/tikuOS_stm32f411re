/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * tiku_syscalls.c - STM32N6 newlib syscall retargeting.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#include "tiku_uart_arch.h"

/**
 * @brief Retarget newlib stdout and stderr to the STM32N6 console UART.
 *
 * This deliberately forwards raw bytes rather than treating the buffer as a
 * format string.  That keeps libc printf output (including embedded percent
 * characters and NUL bytes) separate from tiku_uart_printf's formatter.
 */
int _write(int fd, const void *buffer, size_t length) {
    if (fd != 1 && fd != 2) {
        errno = EBADF;
        return -1;
    }

    if (buffer == NULL && length != 0U) {
        errno = EFAULT;
        return -1;
    }

    /* newlib's syscall result is an int. Normal libc writes are much smaller;
     * cap an oversized request so the return value remains representable. */
    if (length > (size_t)INT_MAX) {
        length = (size_t)INT_MAX;
    }

    int written = tiku_uart_write(buffer, length);
    if (written < 0) {
        errno = EIO;
        return -1;
    }
    return written;
}

/** @brief Print @p v as 0x + eight hex digits, without printf. */
static void sys_put_hex(uint32_t v) {
    static const char hx[] = "0123456789abcdef";
    char s[11];
    int i;

    s[0] = '0';
    s[1] = 'x';
    for (i = 0; i < 8; ++i) {
        s[2 + i] = hx[(v >> (28 - 4 * i)) & 0xFU];
    }
    s[10] = '\0';
    tiku_uart_puts(s);
}

/** @brief Print one assert argument: its address, then the text if any. */
static void sys_put_arg(const char *name, const char *s) {
    tiku_uart_puts(name);
    sys_put_hex((uint32_t)(uintptr_t)s);
    if (s != NULL) {
        tiku_uart_puts(" \"");
        tiku_uart_puts(s);
        tiku_uart_puts("\"");
    }
    tiku_uart_puts("\n");
}

/**
 * @brief Replace newlib's assert handler with one that cannot fault.
 *
 * newlib formats the message with printf and faults on a NULL string, which
 * hides the assertion; ST's relocatable runtime forwards asserts with pointers
 * that may be NULL.  This prints each argument's address before its text and
 * the caller's return address, without printf, then stops.
 */
void __assert_func(const char *file, int line, const char *func,
                   const char *expr) {
    __asm__ volatile ("cpsid i" ::: "memory");
    tiku_uart_puts("\nASSERT caller=");
    sys_put_hex((uint32_t)(uintptr_t)__builtin_return_address(0));
    tiku_uart_puts(" line=");
    sys_put_hex((uint32_t)line);
    tiku_uart_puts("\n");
    sys_put_arg("  file=", file);
    sys_put_arg("  func=", func);
    sys_put_arg("  expr=", expr);
    for (;;) {
        __asm__ volatile ("wfi");
    }
}
