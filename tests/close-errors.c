/* Makes exactly 5 system calls that fail. Used by close-errors.sh. */
#include <unistd.h>

#define FAILING_CALLS 5

int main(void)
{
	char go;
	int i;

	/* The observer attaches while we wait here, so it misses our startup. */
	if (read(STDIN_FILENO, &go, 1) != 1)
		return 1;

	for (i = 0; i < FAILING_CALLS; i++)
		close(-1);

	/* Stay alive until the observer has printed this interval. */
	sleep(3);
	return 0;
}
