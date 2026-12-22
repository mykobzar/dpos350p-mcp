/* newlib system calls for DOOM on the DPOS350P (dpos350p/docs/23_launcher_plan.md L6): files through the firmware's FatFs,
 * memory from the app region after BSS, stdout/stderr into a log kept for the error screen (dg_dpos.c).
 * Relative paths ("doom1.wad", "./default.cfg", ".//.savegame/x") live in /doom on the instrument's USB disk. */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <unistd.h>

#include "../plugin/fw2.h"
#include "dpos_doom.h"

#undef errno
extern int errno;

#define ff_open   ((int (*)(void *, const char *, u8))FW_F_OPEN)
#define ff_read   ((int (*)(void *, void *, u32, u32 *))FW_F_READ)
#define ff_write  ((int (*)(void *, const void *, u32, u32 *))FW_F_WRITE)
#define ff_lseek  ((int (*)(void *, u64))FW_F_LSEEK)
#define ff_close  ((int (*)(void *))FW_F_CLOSE)
#define ff_unlink ((int (*)(const char *))FW_F_UNLINK)
#define ff_mkdir  ((int (*)(const char *))FW_F_MKDIR)

#define MAX_FILES 8
#define FD_BASE   3
#define PATH_MAX_ 160
#define FR_EXIST  8                       /* FatFs FR_EXIST */

static u8 fil[MAX_FILES][FIL_SIZE] __attribute__((aligned(8)));
static u8 used[MAX_FILES];

/* ---- log (stdout/stderr) ---- */
char dg_log[DG_LOG_SIZE];
unsigned dg_log_len;                     /* total bytes written; the buffer keeps the last DG_LOG_SIZE */

static void log_put(const char *s, unsigned n)
{
	while (n--)
		dg_log[dg_log_len++ % DG_LOG_SIZE] = *s++;
}

/* ---- paths ---- */
static const char *map_path(const char *in, char *out)
{
	unsigned o = 0;

	if (in[0] != '/') {
		memcpy(out, "/doom/", 6);
		o = 6;
	}
	while (*in && o < PATH_MAX_ - 1) {
		if (in[0] == '.' && in[1] == '/' && (o == 0 || out[o - 1] == '/')) {
			in += 2;                     /* "./" */
			continue;
		}
		if (*in == '/' && o && out[o - 1] == '/') {
			in++;                        /* "//" */
			continue;
		}
		out[o++] = *in++;
	}
	while (o > 1 && out[o - 1] == '/')
		o--;
	out[o] = 0;
	return out;
}

static void *file_of(int fd)
{
	fd -= FD_BASE;
	return fd >= 0 && fd < MAX_FILES && used[fd] ? fil[fd] : 0;
}

/* ---- the calls newlib needs ---- */
int _open(const char *name, int flags, int mode)
{
	char path[PATH_MAX_];
	u8 m = 0;
	int i;

	(void)mode;
	for (i = 0; i < MAX_FILES && used[i]; i++)
		;
	if (i == MAX_FILES) {
		errno = ENFILE;
		return -1;
	}
	switch (flags & O_ACCMODE) {
	case O_RDONLY: m = FA_READ; break;
	case O_WRONLY: m = FA_WRITE; break;
	default:       m = FA_READ | FA_WRITE; break;
	}
	if (flags & O_TRUNC)
		m |= FA_CREATE_ALWAYS;
	else if (flags & O_CREAT)
		m |= FA_OPEN_ALWAYS;
	if (ff_open(fil[i], map_path(name, path), m) != 0) {
		errno = ENOENT;
		return -1;
	}
	used[i] = 1;
	if (flags & O_APPEND)
		ff_lseek(fil[i], *(u64 *)(fil[i] + FIL_OBJSIZE));
	return i + FD_BASE;
}

int _close(int fd)
{
	void *f = file_of(fd);

	if (!f)
		return fd >= 0 && fd < FD_BASE ? 0 : (errno = EBADF, -1);
	ff_close(f);
	used[fd - FD_BASE] = 0;
	return 0;
}

int _read(int fd, void *buf, size_t n)
{
	void *f = file_of(fd);
	u32 br = 0;

	if (!f) {
		errno = EBADF;
		return -1;
	}
	if (ff_read(f, buf, n, &br) != 0) {
		errno = EIO;
		return -1;
	}
	return (int)br;
}

int _write(int fd, const void *buf, size_t n)
{
	void *f;
	u32 bw = 0;

	if (fd == 1 || fd == 2) {
		log_put(buf, n);
		return (int)n;
	}
	f = file_of(fd);
	if (!f) {
		errno = EBADF;
		return -1;
	}
	if (ff_write(f, buf, n, &bw) != 0) {
		errno = EIO;
		return -1;
	}
	return (int)bw;
}

off_t _lseek(int fd, off_t off, int whence)
{
	u8 *f = file_of(fd);
	s64 pos;

	if (!f) {
		errno = EBADF;
		return -1;
	}
	pos = off;
	if (whence == SEEK_CUR)
		pos += (s64)*(u64 *)(f + FIL_FPTR);
	else if (whence == SEEK_END)
		pos += (s64)*(u64 *)(f + FIL_OBJSIZE);
	if (pos < 0 || ff_lseek(f, (u64)pos) != 0) {
		errno = EINVAL;
		return -1;
	}
	return (off_t)*(u64 *)(f + FIL_FPTR);
}

int _fstat(int fd, struct stat *st)
{
	u8 *f = file_of(fd);

	memset(st, 0, sizeof *st);
	if (f) {
		st->st_mode = S_IFREG | 0644;
		st->st_size = (off_t)*(u64 *)(f + FIL_OBJSIZE);
	} else {
		st->st_mode = S_IFCHR;
	}
	return 0;
}

int _isatty(int fd) { return fd >= 0 && fd < FD_BASE; }

int _unlink(const char *name)
{
	char path[PATH_MAX_];

	if (ff_unlink(map_path(name, path)) != 0) {
		errno = ENOENT;
		return -1;
	}
	return 0;
}

/* The firmware has no f_rename we know of: copy, then delete (used only for savegames: temp file → slot). */
int rename(const char *from, const char *to)
{
	static u8 buf[4096];
	int in, out, n = 0;

	in = _open(from, O_RDONLY, 0);
	if (in < 0)
		return -1;
	out = _open(to, O_WRONLY | O_CREAT | O_TRUNC, 0);
	if (out < 0) {
		_close(in);
		return -1;
	}
	while ((n = _read(in, buf, sizeof buf)) > 0)
		if (_write(out, buf, n) != n) {
			n = -1;
			break;
		}
	_close(in);
	_close(out);
	return n < 0 ? -1 : _unlink(from);
}

int mkdir(const char *name, mode_t mode)
{
	char path[PATH_MAX_];
	int r;

	(void)mode;
	r = ff_mkdir(map_path(name, path));
	if (r != 0 && r != FR_EXIST) {
		errno = EIO;
		return -1;
	}
	return 0;
}

extern char __heap_start[], __heap_end[];

void *_sbrk(ptrdiff_t incr)
{
	static char *brk = __heap_start;
	char *prev = brk;

	if (incr > __heap_end - brk) {
		errno = ENOMEM;
		return (void *)-1;
	}
	brk += incr;
	return prev;
}

int _gettimeofday(struct timeval *tv, void *tz)
{
	u32 ms = REG32(FW_TICK_MS);

	(void)tz;
	tv->tv_sec = ms / 1000;
	tv->tv_usec = ms % 1000 * 1000;
	return 0;
}

clock_t _times(struct tms *t)
{
	memset(t, 0, sizeof *t);
	return REG32(FW_TICK_MS);
}

int _getpid(void) { return 1; }

int _kill(int pid, int sig)
{
	(void)pid;
	(void)sig;
	errno = EINVAL;
	return -1;
}

void _exit(int code)
{
	dg_exit_screen(code);
}
