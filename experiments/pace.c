/*
 * Makes an io-intensive producer send its updates at a fixed rate, without
 * changing the program. The producers read the clock exactly once per update,
 * just before they send it, so this library replaces clock_gettime(): it waits
 * until the update is due, and returns the time when it was due. The latency
 * then also includes the time spent waiting in a producer that cannot keep up.
 *
 * Usage: PACE_RATE=1000 PACE_BURST=1 LD_PRELOAD=.../libpace.so <producer>
 *   PACE_RATE:  updates per second, on average
 *   PACE_BURST: how many updates are due at the same time (1 = evenly spaced)
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <time.h>

#define NSEC_PER_SEC 1000000000LL
/* The first update waits, so that the consumer has time to connect. */
#define START_DELAY_NS NSEC_PER_SEC
/* Sleeping can end late, so the last part of the wait is a loop. */
#define SPIN_NS 200000

typedef int (*clock_fn)(clockid_t, struct timespec *);

static long long to_ns(const struct timespec *ts)
{
	return ts->tv_sec * NSEC_PER_SEC + ts->tv_nsec;
}

static struct timespec from_ns(long long ns)
{
	struct timespec ts = {
		.tv_sec = ns / NSEC_PER_SEC,
		.tv_nsec = ns % NSEC_PER_SEC,
	};

	return ts;
}

static long setting(const char *name)
{
	const char *value = getenv(name);
	long number = value ? atol(value) : 0;

	return number > 0 ? number : 1;
}

int clock_gettime(clockid_t clock, struct timespec *result)
{
	static long long start, updates;
	static long rate, burst;
	static clock_fn real;
	struct timespec now, wake;
	long long due;

	if (!real) {
		real = (clock_fn)dlsym(RTLD_NEXT, "clock_gettime");
		rate = setting("PACE_RATE");
		burst = setting("PACE_BURST");
		real(CLOCK_MONOTONIC, &now);
		start = to_ns(&now) + START_DELAY_NS;
	}

	due = start + updates / burst * burst * NSEC_PER_SEC / rate;
	updates++;

	real(CLOCK_MONOTONIC, &now);
	if (due - to_ns(&now) > SPIN_NS) {
		wake = from_ns(due - SPIN_NS);
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, NULL);
	}
	do {
		real(CLOCK_MONOTONIC, &now);
	} while (to_ns(&now) < due);

	(void)clock; /* the producers only use CLOCK_MONOTONIC */
	*result = from_ns(due);
	return 0;
}
