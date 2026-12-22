/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static void fatal(const char *msg)
{
	perror(msg);
	exit(EXIT_FAILURE);
}

static void read_now(int fd)
{
	uint64_t count;

	/* read the number of times that the timer has expired */
	if (read(fd, &count, sizeof(count)) != sizeof(count)) {
		fatal("read");
	}

	printf("Timer expired %" PRIu64 " times\n", count);
}

int main(void)
{
	/* expire after 1 second, and then every second */
	const struct itimerspec timer_spec = {
		.it_interval = {.tv_sec = 1, .tv_nsec = 0},
		.it_value = {.tv_sec = 1, .tv_nsec = 0},
	};
	int tfd;

	tfd = timerfd_create(CLOCK_MONOTONIC, 0);
	if (tfd == -1) {
		fatal("timerfd_create");
	}

	if (timerfd_settime(tfd, 0, &timer_spec, NULL) == -1) {
		fatal("timerfd_settime");
	}

	/* blocks until the timer expires */
	read_now(tfd);

	/* the timer expires several times while the thread sleeps */
	sleep(3);

	/* does not block, since the timer has already expired */
	read_now(tfd);

	close(tfd);

	printf("Timer closed\n");

	return 0;
}
