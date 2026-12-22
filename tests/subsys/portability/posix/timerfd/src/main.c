/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * These tests also run against timerfd of a Linux host (portability.posix.timerfd.native). They
 * use only one thread, since a host function that blocks stops all Zephyr threads, and measure
 * time only with the POSIX clocks.
 */

#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#ifndef TFD_IOC_SET_TICKS
/* only in <linux/timerfd.h>, which conflicts with <sys/timerfd.h> */
#define TFD_IOC_SET_TICKS _IOW('T', 0, uint64_t)
#endif

#define NS_PER_MS INT64_C(1000000)
#define NS_PER_S  INT64_C(1000000000)

/* A multiple of the tick, also if there are only 100 per second */
#define PERIOD_NS (20 * NS_PER_MS)

#define zassert_errno(_expr, _errno)                                                               \
	do {                                                                                       \
		errno = 0;                                                                         \
		zassert_equal((_expr), -1, #_expr " did not fail");                                \
		zassert_equal(errno, (_errno), #_expr ": errno %d, not " #_errno, errno);          \
	} while (false)

static const clockid_t clocks[] = {CLOCK_MONOTONIC, CLOCK_REALTIME};

static int tfd = -1;

static struct timespec ns_to_ts(int64_t ns)
{
	return (struct timespec){.tv_sec = ns / NS_PER_S, .tv_nsec = ns % NS_PER_S};
}

static int64_t ts_to_ns(const struct timespec *ts)
{
	return ts->tv_sec * NS_PER_S + ts->tv_nsec;
}

static int64_t now_ns(clockid_t clock)
{
	struct timespec ts;

	zassert_ok(clock_gettime(clock, &ts));

	return ts_to_ns(&ts);
}

/* Largest time that a value can be rounded up by */
static int64_t resolution_ns(void)
{
	struct timespec ts;

	zassert_ok(clock_getres(CLOCK_MONOTONIC, &ts));

	return ts_to_ns(&ts);
}

static void sleep_ns(int64_t ns)
{
	struct timespec ts = ns_to_ts(ns);

	zassert_ok(nanosleep(&ts, NULL));
}

static void settime(int flags, int64_t value, int64_t interval)
{
	struct itimerspec its = {
		.it_value = ns_to_ts(value),
		.it_interval = ns_to_ts(interval),
	};

	zassert_ok(timerfd_settime(tfd, flags, &its, NULL), "errno %d", errno);
}

static void reopen(clockid_t clock, int flags)
{
	if (tfd >= 0) {
		zassert_ok(close(tfd));
	}

	tfd = timerfd_create(clock, flags);
	zassert_true(tfd >= 0, "errno %d", errno);
}

static bool readable(int timeout_ms)
{
	struct pollfd pfd = {.fd = tfd, .events = POLLIN};
	int ret = poll(&pfd, 1, timeout_ms);

	zassert_true(ret >= 0, "errno %d", errno);
	zassert_equal(pfd.revents, (ret == 1) ? POLLIN : 0);

	return ret == 1;
}

static uint64_t read_count(void)
{
	uint64_t count = 0;

	zassert_equal(read(tfd, &count, sizeof(count)), sizeof(count), "errno %d", errno);
	zassert_not_equal(count, 0);

	return count;
}

static void assert_disarmed(void)
{
	struct itimerspec its;

	zassert_ok(timerfd_gettime(tfd, &its));
	zassert_equal(ts_to_ns(&its.it_value), 0);
}

ZTEST(timerfd, test_create_invalid)
{
	zassert_errno(timerfd_create(CLOCK_MONOTONIC, 1), EINVAL);
	zassert_errno(timerfd_create(CLOCK_MONOTONIC, ~TFD_NONBLOCK), EINVAL);
	zassert_errno(timerfd_create(1234, 0), EINVAL);
	zassert_errno(timerfd_create(-1, 0), EINVAL);
}

ZTEST(timerfd, test_settime_invalid)
{
	static const struct timespec invalid[] = {
		{.tv_sec = -1, .tv_nsec = 0},
		{.tv_sec = 0, .tv_nsec = -1},
		{.tv_sec = 0, .tv_nsec = NS_PER_S},
	};
	struct itimerspec its = {.it_value = {.tv_sec = 1}};

	if (!IS_ENABLED(CONFIG_NATIVE_LIBC)) {
		/* the 32-bit glibc crashes instead */
		zassert_errno(timerfd_settime(tfd, 0, NULL, NULL), EFAULT);
	}

	zassert_errno(timerfd_settime(tfd, 0x100, &its, NULL), EINVAL);

	ARRAY_FOR_EACH(invalid, i) {
		its = (struct itimerspec){.it_value = invalid[i]};
		zassert_errno(timerfd_settime(tfd, 0, &its, NULL), EINVAL);
		zassert_errno(timerfd_settime(tfd, TFD_TIMER_ABSTIME, &its, NULL), EINVAL);

		its = (struct itimerspec){.it_value = {.tv_sec = 1}, .it_interval = invalid[i]};
		zassert_errno(timerfd_settime(tfd, 0, &its, NULL), EINVAL);
	}

	assert_disarmed();
}

ZTEST(timerfd, test_wrong_fd)
{
	struct itimerspec its = {0};
	int efd = eventfd(0, 0);
	int closed = tfd;

	zassert_true(efd >= 0);
	zassert_errno(timerfd_settime(efd, 0, &its, NULL), EINVAL);
	zassert_errno(timerfd_gettime(efd, &its), EINVAL);
	zassert_ok(close(efd));

	zassert_ok(close(tfd));
	tfd = -1;

	zassert_errno(timerfd_settime(closed, 0, &its, NULL), EBADF);
	zassert_errno(timerfd_gettime(closed, &its), EBADF);
	zassert_errno(timerfd_settime(-1, 0, &its, NULL), EBADF);
	zassert_errno(timerfd_gettime(-1, &its), EBADF);
}

ZTEST(timerfd, test_read_write_size)
{
	uint8_t buf[2 * sizeof(uint64_t) + 1] = {0};
	uint64_t count;

	settime(0, NS_PER_MS, 0);
	zassert_true(readable(-1));

	/* a failed read must not discard the expiration */
	zassert_errno(read(tfd, buf, sizeof(count) - 1), EINVAL);
	zassert_errno(write(tfd, buf, sizeof(count)), EINVAL);

	/* not aligned, and larger than needed */
	zassert_equal(read(tfd, &buf[1], sizeof(buf) - 1), sizeof(count));
	(void)memcpy(&count, &buf[1], sizeof(count));
	zassert_equal(count, 1);
}

ZTEST(timerfd, test_nonblock)
{
	uint64_t count;
	int flags;

	reopen(CLOCK_MONOTONIC, TFD_NONBLOCK);
	zassert_errno(read(tfd, &count, sizeof(count)), EAGAIN);
	zassert_equal(fcntl(tfd, F_GETFL), O_RDWR | O_NONBLOCK);

	settime(0, NS_PER_MS, 0);
	zassert_true(readable(-1));
	zassert_equal(read_count(), 1);
	zassert_errno(read(tfd, &count, sizeof(count)), EAGAIN);

	/* change to blocking and back */
	zassert_ok(fcntl(tfd, F_SETFL, 0));
	zassert_equal(fcntl(tfd, F_GETFL), O_RDWR);
	settime(0, NS_PER_MS, 0);
	zassert_equal(read_count(), 1);

	flags = fcntl(tfd, F_GETFL);
	zassert_ok(fcntl(tfd, F_SETFL, flags | O_NONBLOCK));
	zassert_errno(read(tfd, &count, sizeof(count)), EAGAIN);
}

ZTEST(timerfd, test_one_shot)
{
	/* the short times must not disarm the timer */
	static const int64_t values[] = {1, 1000, 999999, 1500000, 50 * NS_PER_MS};

	ARRAY_FOR_EACH(clocks, i) {
		reopen(clocks[i], 0);

		ARRAY_FOR_EACH(values, j) {
			int64_t start = now_ns(clocks[i]);

			settime(0, values[j], 0);
			zassert_equal(read_count(), 1);
			zassert_true(now_ns(clocks[i]) - start >= values[j], "expired too early");
			assert_disarmed();
		}

		zassert_false(readable(50));
	}
}

ZTEST(timerfd, test_absolute)
{
	ARRAY_FOR_EACH(clocks, i) {
		struct itimerspec its;
		int64_t end;

		reopen(clocks[i], 0);

		/* the previous setting must not matter */
		settime(0, 10 * NS_PER_S, 0);

		end = now_ns(clocks[i]) + 100 * NS_PER_MS;
		settime(TFD_TIMER_ABSTIME, end, 0);

		/* the time that is left is relative */
		zassert_ok(timerfd_gettime(tfd, &its));
		zassert_true(ts_to_ns(&its.it_value) <= 100 * NS_PER_MS + resolution_ns());

		zassert_equal(read_count(), 1);
		zassert_true(now_ns(clocks[i]) >= end, "expired too early");
		assert_disarmed();
	}
}

ZTEST(timerfd, test_absolute_past)
{
	/* the monotonic clock may just have started */
	sleep_ns(11 * PERIOD_NS);

	ARRAY_FOR_EACH(clocks, i) {
		int64_t start;
		uint64_t count;
		uint64_t max;

		reopen(clocks[i], 0);

		settime(TFD_TIMER_ABSTIME, 1, 0);
		zassert_true(readable(-1));
		zassert_equal(read_count(), 1);
		assert_disarmed();

		/* counts the expirations since the start time, and goes on */
		start = now_ns(clocks[i]) - 10 * PERIOD_NS - PERIOD_NS / 2;
		settime(TFD_TIMER_ABSTIME, start, PERIOD_NS);
		zassert_true(readable(-1));
		count = read_count();
		max = 1 + (now_ns(clocks[i]) - start) / PERIOD_NS;
		zassert_between_inclusive(count, 11, max);

		count += read_count();
		max = 1 + (now_ns(clocks[i]) - start) / PERIOD_NS;
		zassert_between_inclusive(count, 12, max);
	}
}

ZTEST(timerfd, test_periodic)
{
	ARRAY_FOR_EACH(clocks, i) {
		struct itimerspec its;
		int64_t start;
		int64_t armed;
		int64_t end;
		uint64_t count;

		reopen(clocks[i], 0);

		start = now_ns(CLOCK_MONOTONIC);
		settime(0, PERIOD_NS, PERIOD_NS);
		armed = now_ns(CLOCK_MONOTONIC);

		zassert_equal(read_count(), 1);

		sleep_ns(5 * PERIOD_NS + PERIOD_NS / 2);

		zassert_ok(timerfd_gettime(tfd, &its));
		zassert_equal(ts_to_ns(&its.it_interval), PERIOD_NS);
		zassert_true(ts_to_ns(&its.it_value) <= PERIOD_NS + resolution_ns());

		end = now_ns(CLOCK_MONOTONIC);
		count = 1 + read_count();

		/* the first expiration may be up to a tick later than requested */
		zassert_true(count >= (end - armed) / PERIOD_NS - 1, "%u", (unsigned int)count);
		zassert_true(count <= (now_ns(CLOCK_MONOTONIC) - start) / PERIOD_NS, "%u",
			     (unsigned int)count);
	}
}

ZTEST(timerfd, test_settime_replaces)
{
	struct itimerspec its = {
		.it_value = ns_to_ts(10 * NS_PER_S),
		.it_interval = ns_to_ts(1234567),
	};
	struct itimerspec old;

	reopen(CLOCK_MONOTONIC, TFD_NONBLOCK);

	/* never set */
	zassert_ok(timerfd_settime(tfd, 0, &its, &old));
	zassert_equal(ts_to_ns(&old.it_value), 0);
	zassert_equal(ts_to_ns(&old.it_interval), 0);

	/* running, and both arguments point to the same object */
	sleep_ns(PERIOD_NS);
	old.it_value = ns_to_ts(PERIOD_NS);
	old.it_interval = ns_to_ts(PERIOD_NS);
	zassert_ok(timerfd_settime(tfd, 0, &old, &old));
	zassert_true(ts_to_ns(&old.it_value) <= 10 * NS_PER_S - PERIOD_NS + resolution_ns());
	zassert_true(ts_to_ns(&old.it_value) > 0);
	zassert_equal(ts_to_ns(&old.it_interval), 1234567);

	/* the expirations of the old setting are discarded */
	zassert_true(readable(-1));
	settime(0, 10 * NS_PER_S, 0);
	zassert_false(readable(0));
	zassert_errno(read(tfd, &its, sizeof(its)), EAGAIN);
	zassert_false(readable(2 * PERIOD_NS / NS_PER_MS));
}

ZTEST(timerfd, test_disarm)
{
	struct itimerspec its;

	settime(0, PERIOD_NS, PERIOD_NS);
	zassert_true(readable(-1));

	/* also discards the expirations */
	settime(0, 0, 0);
	assert_disarmed();
	zassert_false(readable(2 * PERIOD_NS / NS_PER_MS));

	/* an interval does not start the timer */
	settime(0, 0, PERIOD_NS);
	zassert_ok(timerfd_gettime(tfd, &its));
	zassert_equal(ts_to_ns(&its.it_value), 0);
	zassert_equal(ts_to_ns(&its.it_interval), PERIOD_NS);
	zassert_false(readable(2 * PERIOD_NS / NS_PER_MS));
}

ZTEST(timerfd, test_large_values)
{
	struct itimerspec its = {
		.it_value = {.tv_sec = INT32_MAX, .tv_nsec = NS_PER_S - 1},
		.it_interval = {.tv_sec = INT32_MAX, .tv_nsec = NS_PER_S - 1},
	};

	zassert_ok(timerfd_settime(tfd, 0, &its, NULL));
	zassert_ok(timerfd_gettime(tfd, &its));
	zassert_true(its.it_value.tv_sec >= INT32_MAX - 60);
	zassert_equal(its.it_interval.tv_sec, INT32_MAX);
	zassert_equal(its.it_interval.tv_nsec, NS_PER_S - 1);
	zassert_false(readable(20));

	if (sizeof(time_t) < sizeof(int64_t)) {
		return;
	}

	/* cannot be represented in ticks or nanoseconds */
	its.it_value.tv_sec = (time_t)INT64_MAX;
	its.it_interval.tv_sec = (time_t)INT64_MAX;
	zassert_ok(timerfd_settime(tfd, 0, &its, NULL));
	zassert_false(readable(20));
	zassert_ok(timerfd_settime(tfd, TFD_TIMER_ABSTIME, &its, NULL));
	zassert_false(readable(20));

	/* the interval must not overflow after the first expiration */
	its.it_value = ns_to_ts(NS_PER_MS);
	zassert_ok(timerfd_settime(tfd, 0, &its, NULL));
	zassert_equal(read_count(), 1);
	zassert_false(readable(20));
}

ZTEST(timerfd, test_poll_eventfd)
{
	int efd = eventfd(0, 0);
	struct pollfd pfds[] = {
		{.fd = efd, .events = POLLIN},
		{.fd = tfd, .events = POLLIN},
	};
	uint64_t count = 1;

	zassert_true(efd >= 0);
	zassert_equal(poll(pfds, ARRAY_SIZE(pfds), 20), 0);

	/* only the timer */
	settime(0, PERIOD_NS, 0);
	zassert_equal(poll(pfds, ARRAY_SIZE(pfds), -1), 1);
	zassert_equal(pfds[0].revents, 0);
	zassert_equal(pfds[1].revents, POLLIN);

	/* both */
	zassert_equal(write(efd, &count, sizeof(count)), sizeof(count));
	zassert_equal(poll(pfds, ARRAY_SIZE(pfds), -1), 2);
	zassert_equal(pfds[0].revents, POLLIN);
	zassert_equal(pfds[1].revents, POLLIN);

	/* only the eventfd */
	zassert_equal(read_count(), 1);
	zassert_equal(poll(pfds, ARRAY_SIZE(pfds), -1), 1);
	zassert_equal(pfds[0].revents, POLLIN);
	zassert_equal(pfds[1].revents, 0);

	/* a timer is never writable */
	pfds[1].events = POLLOUT;
	zassert_equal(poll(&pfds[1], 1, 0), 0);

	zassert_ok(close(efd));
}

ZTEST(timerfd, test_select_eventfd)
{
	int efd = eventfd(0, 0);
	int nfds = MAX(efd, tfd) + 1;
	struct timeval timeout = {.tv_usec = 20000};
	fd_set fds;

	zassert_true(efd >= 0);

	FD_ZERO(&fds);
	FD_SET(efd, &fds);
	FD_SET(tfd, &fds);
	zassert_equal(select(nfds, &fds, NULL, NULL, &timeout), 0);

	settime(0, PERIOD_NS, 0);
	FD_ZERO(&fds);
	FD_SET(efd, &fds);
	FD_SET(tfd, &fds);
	zassert_equal(select(nfds, &fds, NULL, NULL, NULL), 1);
	zassert_false(FD_ISSET(efd, &fds));
	zassert_true(FD_ISSET(tfd, &fds));

	zassert_ok(close(efd));
}

ZTEST(timerfd, test_close_running)
{
	/* a new timer must not get the expirations of the one that was closed */
	for (int i = 0; i < 5; i++) {
		reopen(CLOCK_MONOTONIC, 0);
		assert_disarmed();
		settime(0, NS_PER_MS, NS_PER_MS);
		zassert_true(readable(-1));
	}

	reopen(CLOCK_MONOTONIC, 0);
	zassert_false(readable(50));
}

ZTEST(timerfd, test_set_ticks)
{
	uint64_t ticks = 42;

	reopen(CLOCK_MONOTONIC, TFD_NONBLOCK);

	if ((ioctl(tfd, TFD_IOC_SET_TICKS, &ticks) < 0) && (errno == ENOTTY)) {
		/* depends on the configuration of the Linux kernel, and not for 32-bit programs */
		ztest_test_skip();
	}

	zassert_true(readable(0));
	zassert_equal(read_count(), 42);
	zassert_false(readable(0));

	ticks = 0;
	zassert_errno(ioctl(tfd, TFD_IOC_SET_TICKS, &ticks), EINVAL);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	reopen(CLOCK_MONOTONIC, 0);
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	if (tfd >= 0) {
		(void)close(tfd);
		tfd = -1;
	}
}

ZTEST_SUITE(timerfd, NULL, NULL, before, after, NULL);
