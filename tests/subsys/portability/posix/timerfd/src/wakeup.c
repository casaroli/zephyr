/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#define STACK_SIZE (2048 + CONFIG_TEST_EXTRA_STACK_SIZE)

static K_THREAD_STACK_DEFINE(stack, STACK_SIZE);
static struct k_thread thread;

static void set_ticks(void *p1, void *p2, void *p3)
{
	uint64_t ticks = 7;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	zassert_ok(ioctl(POINTER_TO_INT(p1), TFD_IOC_SET_TICKS, &ticks));
}

static void set_ticks_later(int fd)
{
	k_thread_create(&thread, stack, K_THREAD_STACK_SIZEOF(stack), set_ticks, INT_TO_POINTER(fd),
			NULL, NULL, K_PRIO_PREEMPT(1), 0, K_MSEC(50));
}

ZTEST(timerfd_wakeup, test_set_ticks)
{
	int fd = timerfd_create(CLOCK_MONOTONIC, 0);
	struct pollfd pfd = {.fd = fd, .events = POLLIN};
	uint64_t count;

	zassert_true(fd >= 0);

	/* wakes a thread that is blocked in read() */
	set_ticks_later(fd);
	zassert_equal(read(fd, &count, sizeof(count)), sizeof(count));
	zassert_equal(count, 7);
	zassert_ok(k_thread_join(&thread, K_FOREVER));

	/* and one that is blocked in poll() */
	set_ticks_later(fd);
	zassert_equal(poll(&pfd, 1, -1), 1);
	zassert_equal(pfd.revents, POLLIN);
	zassert_ok(k_thread_join(&thread, K_FOREVER));

	zassert_ok(close(fd));
}

ZTEST_SUITE(timerfd_wakeup, NULL, NULL, NULL, NULL, NULL);
