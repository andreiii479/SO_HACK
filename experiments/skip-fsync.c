/*
 * Makes a program call fsync less often, without changing it: only every
 * FSYNC_EVERY-th call reaches the kernel.
 *
 * Usage: FSYNC_EVERY=10 LD_PRELOAD=.../libskip-fsync.so <program>
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

int fsync(int fd)
{
	static long every, calls;

	if (!every) {
		const char *value = getenv("FSYNC_EVERY");

		every = value ? atol(value) : 0;
		if (every < 1)
			every = 1;
	}

	if (++calls % every)
		return 0;
	return syscall(SYS_fsync, fd);
}
