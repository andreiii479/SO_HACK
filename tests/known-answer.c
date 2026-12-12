/*
 * A program for which we know the answer. Each thread runs on its own core and
 * spends 3 seconds in each phase:
 *   compute: a loop;
 *   sleep:   clock_nanosleep;
 *   compete: the same loop, with another process on the same core.
 * At the end, it prints its own measurements as JSON. Used by known-answer.sh.
 *
 * Usage: known-answer [THREADS]
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PHASE_MS 3000.0
#define MAX_THREADS 8

struct phase {
	double elapsed_ms;
	double cpu_ms;
};

struct worker {
	pthread_t thread;
	int cpu;
	struct phase compute, sleep, compete;
};

static double clock_ms(clockid_t clock)
{
	struct timespec ts;

	clock_gettime(clock, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* These clocks are read without a system call on most machines. */
static void spin(void)
{
	double end = clock_ms(CLOCK_MONOTONIC) + PHASE_MS;

	while (clock_ms(CLOCK_MONOTONIC) < end)
		;
}

static void sleep_once(void)
{
	struct timespec ts = { .tv_sec = PHASE_MS / 1000 };

	clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, NULL);
}

static struct phase measure(void (*work)(void))
{
	double start = clock_ms(CLOCK_MONOTONIC);
	double cpu = clock_ms(CLOCK_THREAD_CPUTIME_ID);
	struct phase result;

	work();
	result.elapsed_ms = clock_ms(CLOCK_MONOTONIC) - start;
	result.cpu_ms = clock_ms(CLOCK_THREAD_CPUTIME_ID) - cpu;
	return result;
}

/* Start a process that computes on the same core until it is killed. */
static pid_t start_competitor(void)
{
	pid_t pid = fork();

	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		for (;;)
			;
	}
	if (pid < 0) {
		perror("fork");
		exit(1);
	}
	return pid;
}

static void *run(void *arg)
{
	struct worker *w = arg;
	cpu_set_t set;
	pid_t pid;

	CPU_ZERO(&set);
	CPU_SET(w->cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set)) {
		perror("sched_setaffinity");
		exit(1);
	}

	w->compute = measure(spin);
	w->sleep = measure(sleep_once);

	pid = start_competitor();
	w->compete = measure(spin);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);

	return NULL;
}

int main(int argc, char **argv)
{
	int threads = argc > 1 ? atoi(argv[1]) : 1;
	int cpus = sysconf(_SC_NPROCESSORS_ONLN);
	double on_cpu = 0, waiting = 0, blocked = 0;
	struct worker workers[MAX_THREADS];
	int i;

	if (threads < 1 || threads > MAX_THREADS || threads > cpus) {
		fprintf(stderr, "Usage: %s [THREADS]\n", argv[0]);
		return 1;
	}

	/* The main thread is also a worker, so it does not wait for the others. */
	for (i = threads - 1; i >= 0; i--) {
		workers[i].cpu = cpus - 1 - i;
		if (i == 0)
			run(&workers[i]);
		else if (pthread_create(&workers[i].thread, NULL, run,
					&workers[i]))
			return 1;
	}
	for (i = 1; i < threads; i++)
		pthread_join(workers[i].thread, NULL);

	for (i = 0; i < threads; i++) {
		const struct worker *w = &workers[i];

		on_cpu += w->compute.cpu_ms + w->sleep.cpu_ms + w->compete.cpu_ms;
		waiting += w->compute.elapsed_ms - w->compute.cpu_ms +
			   w->compete.elapsed_ms - w->compete.cpu_ms;
		blocked += w->sleep.elapsed_ms - w->sleep.cpu_ms;
	}
	printf("{\"on_cpu_ms\":%.3f,\"waiting_ms\":%.3f,\"blocked_ms\":%.3f}\n",
	       on_cpu, waiting, blocked);
	return 0;
}
