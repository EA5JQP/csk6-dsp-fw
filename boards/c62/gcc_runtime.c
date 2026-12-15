/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Runtime support for GNU toolchain builds (XTENSA_TOOLCHAIN=gcc): the system
 * calls newlib expects on bare metal (it is built without its own), plus
 * abort(), which newlib leaves to the platform. With xt-clang the toolchain's
 * libc provides all of this.
 *
 * There is no console and no file system: output is discarded, the heap is
 * the linker script's .heap region (64 KB), and exit/abort stop the CP.
 * xt_putchar()/xt_vprintf() stand in for Cadence's libxtutil (XOS's debug
 * output, off unless xos_debug_print is set) and discard their output too.
 */
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

extern char _heap_start[], _heap_sentry[];	/* c62_dsp.ld */

void *_sbrk(ptrdiff_t increment)
{
	static char *brk = _heap_start;
	char *old = brk;

	if (increment > _heap_sentry - brk || increment < _heap_start - brk) {
		errno = ENOMEM;
		return (void *)-1;
	}
	brk += increment;
	return old;
}

__attribute__((noreturn)) void _exit(int status)
{
	(void)status;
	for (;;)
		__asm__ volatile("waiti 15");
}

__attribute__((noreturn)) void abort(void)
{
	_exit(1);
}

int _write(int fd, const void *buf, size_t count)
{
	(void)fd;
	(void)buf;
	return (int)count;
}

int _read(int fd, void *buf, size_t count)
{
	(void)fd;
	(void)buf;
	(void)count;
	return 0;
}

int _close(int fd)
{
	(void)fd;
	return -1;
}

int _fstat(int fd, struct stat *st)
{
	(void)fd;
	st->st_mode = S_IFCHR;
	return 0;
}

int _isatty(int fd)
{
	(void)fd;
	return 1;
}

int _lseek(int fd, int offset, int whence)
{
	(void)fd;
	(void)offset;
	(void)whence;
	return 0;
}

int _kill(int pid, int sig)
{
	(void)pid;
	(void)sig;
	errno = EINVAL;
	return -1;
}

int _getpid(void)
{
	return 1;
}

int xt_putchar(int c)
{
	return c;
}

int xt_vprintf(const char *fmt, va_list ap)
{
	(void)fmt;
	(void)ap;
	return 0;
}
