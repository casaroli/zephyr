/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The behavior that is common with Linux is tested in tests/subsys/portability/posix/timerfd. The
 * tests here are for what depends on Zephyr: threads that wait while another one uses the file
 * descriptor, races with the timer interrupt, and limits.
 */

#include <errno.h>
#include <stdint.h>
#include <time.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/clock.h>
#include <zephyr/sys/fdtable.h>
#include <zephyr/sys/timeutil.h>
#include <zephyr/sys/util.h>
#include <zephyr/zvfs/eventfd.h>
#include <zephyr/zvfs/timerfd.h>
#include <zephyr/ztest.h>

#define NUM_THREADS 3
#define STACK_SIZE  (2048 + CONFIG_TEST_EXTRA_STACK_SIZE)

#define TICK_NS (NSEC_PER_SEC / CONFIG_SYS_CLOCK_TICKS_PER_SEC)
#define TICK_US (USEC_PER_SEC / CONFIG_SYS_CLOCK_TICKS_PER_SEC)

/* Range of the times at which a stress test reads, relative to the expiration */
#define STRESS_BEFORE_US 50
#define STRESS_AFTER_US  250

/* The first file descriptors can be stdin, stdout and stderr */
#define FIRST_FD (IS_ENABLED(CONFIG_POSIX_DEVICE_IO) ? 3 : 0)

#define POLL_TIMEOUT_MS 1000

/* Enough to be sure that a thread does not end */
#define LONG_WAIT K_SECONDS(5)

struct result {
	int fd;
	int ret;
	int err;
	uint64_t count;
	short revents;
	uint32_t elapsed_ms;
};

static K_THREAD_STACK_ARRAY_DEFINE(stacks, NUM_THREADS, STACK_SIZE);
static struct k_thread threads[NUM_THREADS];
static struct result results[NUM_THREADS];

static void settime(int fd, int flags, int64_t value_ns, int64_t interval_ns)
{
	struct zvfs_itimerspec its = {
		.it_value = {value_ns / NSEC_PER_SEC, value_ns % NSEC_PER_SEC},
		.it_interval = {interval_ns / NSEC_PER_SEC, interval_ns % NSEC_PER_SEC},
	};

	zassert_ok(zvfs_timerfd_settime(fd, flags, &its, NULL), "errno %d", errno);
}

static int create(int flags)
{
	int fd = zvfs_timerfd(SYS_CLOCK_MONOTONIC, flags);

	zassert_true(fd >= 0, "errno %d", errno);

	return fd;
}

static void start_threads(k_thread_entry_t entry, int fd, int num)
{
	for (int i = 0; i < num; i++) {
		results[i] = (struct result){.fd = fd};
		k_thread_create(&threads[i], stacks[i], K_THREAD_STACK_SIZEOF(stacks[i]), entry,
				&results[i], NULL, NULL, K_PRIO_PREEMPT(1 + i), 0, K_NO_WAIT);
	}

	/* let them block */
	k_msleep(50);
}

static void join_threads(int num)
{
	int blocked = 0;

	for (int i = 0; i < num; i++) {
		if (k_thread_join(&threads[i], LONG_WAIT) != 0) {
			k_thread_abort(&threads[i]);
			blocked++;
		}
	}

	zassert_equal(blocked, 0, "%d threads did not wake up", blocked);
}

static void read_thread(void *p1, void *p2, void *p3)
{
	struct result *res = p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	res->ret = zvfs_timerfd_read(res->fd, &res->count);
	res->err = errno;
}

static void poll_thread(void *p1, void *p2, void *p3)
{
	struct result *res = p1;
	struct zvfs_pollfd pfd = {.fd = res->fd, .events = ZVFS_POLLIN};
	int64_t start = k_uptime_get();

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	res->ret = zvfs_poll(&pfd, 1, POLL_TIMEOUT_MS);
	res->elapsed_ms = k_uptime_get() - start;
	res->revents = pfd.revents;
}

/* Poll with a high priority and read, so that a thread that also polls finds nothing */
static void poll_and_read_thread(void *p1, void *p2, void *p3)
{
	struct result *res = p1;

	poll_thread(p1, p2, p3);
	read_thread(p1, p2, p3);
	zassert_ok(res->ret);
}

ZTEST(zvfs_timerfd, test_invalid)
{
	struct zvfs_itimerspec its = {0};
	uint64_t count;
	int fd;
	int efd;

	/* only the values of Zephyr are clocks here */
	zassert_equal(zvfs_timerfd(0, 0), -1);
	zassert_equal(errno, EINVAL);

	fd = create(0);
	zassert_equal(zvfs_timerfd_read(fd, NULL), -1);
	zassert_equal(errno, EFAULT);
	zassert_equal(zvfs_timerfd_gettime(fd, NULL), -1);
	zassert_equal(errno, EFAULT);
	zassert_ok(zvfs_close(fd));

	zassert_equal(zvfs_timerfd_read(fd, &count), -1);
	zassert_equal(errno, EBADF);

	efd = zvfs_eventfd(1, 0);
	zassert_true(efd >= 0);
	zassert_equal(zvfs_timerfd_read(efd, &count), -1);
	zassert_equal(errno, EINVAL);
	zassert_equal(zvfs_timerfd_settime(efd, 0, &its, NULL), -1);
	zassert_equal(errno, EINVAL);
	zassert_ok(zvfs_close(efd));
}

ZTEST(zvfs_timerfd, test_stat)
{
	struct zvfs_stat st;
	int fd = create(0);

	zassert_ok(zvfs_fstat(fd, &st));
	zassert_equal(st.size, 0);
	zassert_equal(st.mode, 0600);
	zassert_ok(zvfs_close(fd));
}

ZTEST(zvfs_timerfd, test_exhaustion)
{
	int fds[CONFIG_ZVFS_TIMERFD_MAX];
	int reserved[ZVFS_OPEN_SIZE];
	int num = 0;
	int ret;
	int err;

	ARRAY_FOR_EACH(fds, i) {
		fds[i] = create(0);
	}

	/* no free timer */
	zassert_equal(zvfs_timerfd(SYS_CLOCK_MONOTONIC, 0), -1);
	zassert_equal(errno, ENOMEM);

	zassert_ok(zvfs_close(fds[0]));
	fds[0] = create(0);
	zassert_ok(zvfs_close(fds[0]));

	/* no free file descriptor */
	while (true) {
		int fd = zvfs_reserve_fd();

		if (fd < 0) {
			break;
		}

		reserved[num++] = fd;
	}

	ret = zvfs_timerfd(SYS_CLOCK_MONOTONIC, 0);
	err = errno;

	while (num > 0) {
		zvfs_free_fd(reserved[--num]);
	}

	zassert_equal(ret, -1);
	zassert_equal(err, ENFILE);

	/* nothing was lost in the calls that failed */
	fds[0] = create(0);
	ARRAY_FOR_EACH(fds, i) {
		zassert_ok(zvfs_close(fds[i]));
	}
}

ZTEST(zvfs_timerfd, test_remaining)
{
	struct zvfs_itimerspec its;
	int fd = create(0);

	/* not longer than requested, although the kernel adds a tick */
	settime(fd, 0, 100 * TICK_NS, 0);
	zassert_ok(zvfs_timerfd_gettime(fd, &its));
	zassert_equal(its.it_value.tv_sec, 100 * TICK_NS / NSEC_PER_SEC);
	zassert_true(its.it_value.tv_nsec <= 100 * TICK_NS % NSEC_PER_SEC);
	zassert_ok(zvfs_close(fd));
}

ZTEST(zvfs_timerfd, test_realtime_offset)
{
	const struct timespec date = {.tv_sec = 1700000000, .tv_nsec = 123456789};
	struct zvfs_itimerspec its = {0};
	struct timespec now;
	uint64_t count;
	int fd = zvfs_timerfd(SYS_CLOCK_REALTIME, 0);

	zassert_true(fd >= 0);
	zassert_ok(sys_clock_settime(SYS_CLOCK_REALTIME, &date));

	its.it_value = date;
	its.it_value.tv_sec += 1;
	zassert_ok(zvfs_timerfd_settime(fd, ZVFS_TFD_TIMER_ABSTIME, &its, NULL));
	zassert_ok(zvfs_timerfd_read(fd, &count));
	zassert_equal(count, 1);
	zassert_ok(sys_clock_gettime(SYS_CLOCK_REALTIME, &now));
	zassert_true(timespec_compare(&now, &its.it_value) >= 0);
	zassert_true(now.tv_sec < date.tv_sec + 10);

	/* a start before the system was started, in the time of this clock */
	its.it_value.tv_sec = date.tv_sec - 3600;
	its.it_interval.tv_sec = 60;
	zassert_ok(zvfs_timerfd_settime(fd, ZVFS_TFD_TIMER_ABSTIME, &its, NULL));
	zassert_ok(zvfs_timerfd_read(fd, &count));
	zassert_equal(count, 61);

	zassert_ok(zvfs_close(fd));
}

ZTEST(zvfs_timerfd, test_blocked_read)
{
	int fd = create(0);

	/* the timer can be set while a thread is blocked in a read */
	start_threads(read_thread, fd, 1);
	settime(fd, 0, NSEC_PER_MSEC, 0);
	join_threads(1);
	zassert_ok(results[0].ret);
	zassert_equal(results[0].count, 1);

	/* also with a time that has passed */
	start_threads(read_thread, fd, 1);
	settime(fd, ZVFS_TFD_TIMER_ABSTIME, 1, 0);
	join_threads(1);
	zassert_ok(results[0].ret);
	zassert_equal(results[0].count, 1);

	/* each expiration is for one thread */
	start_threads(read_thread, fd, NUM_THREADS);
	settime(fd, 0, 50 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
	join_threads(NUM_THREADS);
	for (int i = 0; i < NUM_THREADS; i++) {
		zassert_ok(results[i].ret);
		zassert_true(results[i].count >= 1);
	}

	zassert_ok(zvfs_close(fd));
}

ZTEST(zvfs_timerfd, test_close_blocked_read)
{
	int fd = create(0);

	settime(fd, 0, 60 * (int64_t)NSEC_PER_SEC, 0);
	start_threads(read_thread, fd, NUM_THREADS);
	zassert_ok(zvfs_close(fd));
	join_threads(NUM_THREADS);
	for (int i = 0; i < NUM_THREADS; i++) {
		zassert_equal(results[i].ret, -1);
		zassert_equal(results[i].err, EBADF);
	}
}

ZTEST(zvfs_timerfd, test_blocked_poll)
{
	int fd = create(0);

	/* one expiration wakes all threads */
	start_threads(poll_thread, fd, NUM_THREADS);
	settime(fd, 0, NSEC_PER_MSEC, 0);
	join_threads(NUM_THREADS);
	for (int i = 0; i < NUM_THREADS; i++) {
		zassert_equal(results[i].ret, 1);
		zassert_equal(results[i].revents, ZVFS_POLLIN);
		zassert_true(results[i].elapsed_ms < POLL_TIMEOUT_MS);
	}

	zassert_ok(zvfs_close(fd));
}

ZTEST(zvfs_timerfd, test_close_blocked_poll)
{
	int fd = create(0);

	start_threads(poll_thread, fd, NUM_THREADS);
	zassert_ok(zvfs_close(fd));
	join_threads(NUM_THREADS);
	for (int i = 0; i < NUM_THREADS; i++) {
		zassert_equal(results[i].ret, 1);
		zassert_equal(results[i].revents, ZVFS_POLLNVAL);
		zassert_true(results[i].elapsed_ms < POLL_TIMEOUT_MS);
	}
}

ZTEST(zvfs_timerfd, test_poll_lost_to_other_thread)
{
	int fd = create(0);

	/* without SMP, the first thread always reads before the second one can check */
	start_threads(poll_and_read_thread, fd, 1);
	results[1] = (struct result){.fd = fd};
	k_thread_create(&threads[1], stacks[1], K_THREAD_STACK_SIZEOF(stacks[1]), poll_thread,
			&results[1], NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	k_msleep(50);
	settime(fd, 0, NSEC_PER_MSEC, 0);
	join_threads(2);

	/* a poll ends early only if there is something to report */
	zassert_true((results[1].ret == 1) || (results[1].elapsed_ms >= POLL_TIMEOUT_MS), "%u ms",
		     results[1].elapsed_ms);

	zassert_ok(zvfs_close(fd));
}

static void wait_for_tick(k_ticks_t tick)
{
	while (k_uptime_ticks() < tick) {
		k_busy_wait(1);
	}
}

static void stress_read_thread(void *p1, void *p2, void *p3)
{
	struct result *res = p1;
	int64_t end = k_uptime_get() + CONFIG_TEST_STRESS_DURATION_MS;
	uint32_t delay_us = 0;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	/* Read a timer that expires only once, at a time close to its expiration: from a bit
	 * before it to a bit after it, because the interrupt may be late on an emulator.
	 */
	while (k_uptime_get() < end) {
		k_ticks_t start = k_uptime_ticks() + 1;
		uint64_t count = 0;

		wait_for_tick(start);
		settime(res->fd, 0, TICK_NS, 0);

		/* The kernel adds a tick to a relative time */
		wait_for_tick(start + 1);
		k_busy_wait(TICK_US - STRESS_BEFORE_US + delay_us);
		delay_us = (delay_us + 1) % (STRESS_BEFORE_US + STRESS_AFTER_US);

		zassert_ok(zvfs_timerfd_read(res->fd, &count));
		zassert_equal(count, 1);
		res->count++;
	}
}

ZTEST(zvfs_timerfd, test_stress_read)
{
	int fd = create(0);
	uint64_t last;

	start_threads(stress_read_thread, fd, 1);

	/* a wakeup that is lost blocks the thread forever */
	do {
		last = results[0].count;
		if (k_thread_join(&threads[0], K_SECONDS(2)) == 0) {
			break;
		}
	} while (results[0].count != last);

	TC_PRINT("%u reads\n", (unsigned int)results[0].count);
	join_threads(1);
	zassert_ok(zvfs_close(fd));
}

ZTEST(zvfs_timerfd, test_stress_settime)
{
	int64_t end = k_uptime_get() + CONFIG_TEST_STRESS_DURATION_MS;
	uint32_t delay_us = 0;
	uint32_t loops = 0;

	/* Replace or close a timer close to one of its expirations, which must not be counted for
	 * the new setting or for the next timer.
	 */
	while (k_uptime_get() < end) {
		uint64_t count;
		int fd = create(ZVFS_TFD_NONBLOCK);

		k_busy_wait(10);
		zassert_equal(zvfs_timerfd_read(fd, &count), -1, "expiration after close");

		settime(fd, 0, 1, 1);
		k_busy_wait(delay_us);
		delay_us = (delay_us + 7) % (3 * TICK_US);

		settime(fd, 0, 60 * (int64_t)NSEC_PER_SEC, 0);
		k_busy_wait(10);
		zassert_equal(zvfs_timerfd_read(fd, &count), -1, "expiration of old setting");
		zassert_equal(errno, EAGAIN);

		settime(fd, 0, 1, 1);
		k_busy_wait(delay_us);
		zassert_ok(zvfs_close(fd));
		loops++;
	}

	TC_PRINT("%u loops\n", loops);
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	/* Close what a test that failed left open, so that it does not affect the next one. This
	 * fails for the file descriptors that are not open.
	 */
	for (int fd = FIRST_FD; fd < ZVFS_OPEN_SIZE; fd++) {
		(void)zvfs_close(fd);
	}
}

ZTEST_SUITE(zvfs_timerfd, NULL, NULL, NULL, after, NULL);
