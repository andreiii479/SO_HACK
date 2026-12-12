/*
 * The same mistake as the original cpu-intensive/shm producer: a mutex in shared
 * memory, initialized as private to one process. Here it always hangs. Used by
 * private-mutex.sh.
 */
#include <pthread.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void)
{
	pthread_mutex_t *mutex = mmap(NULL, sizeof(*mutex),
				      PROT_READ | PROT_WRITE,
				      MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	pid_t child;

	if (mutex == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	pthread_mutex_init(mutex, NULL);
	pthread_mutex_lock(mutex);

	child = fork();
	if (child < 0) {
		perror("fork");
		return 1;
	}
	if (child == 0) {
		pthread_mutex_lock(mutex); /* never returns */
		return 0;
	}

	printf("%d\n", child);
	fflush(stdout);

	/* Unlock while the child waits. It should wake up, but it does not. */
	sleep(1);
	pthread_mutex_unlock(mutex);
	pause();
	return 0;
}
