/* What the programs use of POSIX and the C library of Windows lacks. packaging/build.sh
 * includes it before every file there; the sources know nothing of Windows. */
#ifndef HACKEMU_WINDOWS_H
#define HACKEMU_WINDOWS_H

#include <fcntl.h>
#include <io.h>
#include <signal.h>
#include <stdlib.h>

/* No CR LF, neither in files nor on stdout */
__attribute__((constructor)) static void binary_files(void)
{
	_set_fmode(_O_BINARY);
	_setmode(1, _O_BINARY);
}

#define realpath(path, buffer) _fullpath(buffer, path, _MAX_PATH)

struct sigaction {
	void (*sa_handler)(int);
	int sa_mask, sa_flags;
};
#define sigemptyset(set) (*(set) = 0)
#define sigaction(sig, new, old) windows_sigaction(sig, new)

static void (*windows_handler)(int);

/* Windows forgets the handler each time it calls it. */
__attribute__((unused)) static void windows_signal(int sig)
{
	signal(sig, windows_signal);
	windows_handler(sig);
}

__attribute__((unused)) static int (windows_sigaction)(int sig, const struct sigaction *new)
{
	windows_handler = new->sa_handler;
	return signal(sig, windows_signal) == SIG_ERR ? -1 : 0;
}

#endif
