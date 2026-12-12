/*
 * The worst case for a tool that looks at every system call: a loop of the
 * cheapest one. Prints the time per call, in ns. Used by overhead.sh.
 *
 * Usage: syscall-loop CALLS
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static double now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e9 + ts.tv_nsec;
}

int main(int argc, char **argv)
{
	long calls = argc == 2 ? atol(argv[1]) : 0;
	double start;
	long i;

	if (calls <= 0) {
		fprintf(stderr, "Usage: %s CALLS\n", argv[0]);
		return 1;
	}

	start = now_ns();
	for (i = 0; i < calls; i++)
		syscall(SYS_getppid);
	printf("%.1f\n", (now_ns() - start) / calls);
	return 0;
}
