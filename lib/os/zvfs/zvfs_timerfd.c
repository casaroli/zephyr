/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/dlist.h>
#include <zephyr/sys/fdtable.h>
#include <zephyr/sys/minmax.h>
#include <zephyr/sys/sem.h>
#include <zephyr/sys/timeutil.h>
#include <zephyr/sys/util.h>
#include <zephyr/zvfs/timerfd.h>

/* Limit for each time, so that the sum of a few of them does not overflow */
#define TICKS_MAX (INT64_MAX / 4)

struct zvfs_timerfd {
	struct k_timer timer;
	/* Wakes the threads that are blocked in a read */
	struct k_sem read_sem;
	/* Raised while cnt is not 0, and after the file was closed */
	struct k_poll_signal read_sig;
	/* Protects the members below against the timer interrupt */
	struct k_spinlock lock;
	/* Mutex of the file descriptor, held during all operations but ioctl */
	struct k_mutex *fd_lock;
	/* Number of expirations since the last read */
	uint64_t cnt;
	/* Changes when the file is closed */
	uint32_t generation;
	int clockid;
	int flags;
	bool in_use;
	struct timespec interval;
	k_ticks_t period;
	/* Longest time until the next expiration that is reported */
	k_ticks_t remaining_max;
};

/* Protects the allocation of tfds */
static SYS_SEM_DEFINE(tfds_lock, 1, 1);
static struct zvfs_timerfd tfds[CONFIG_ZVFS_TIMERFD_MAX];
static const struct fd_op_vtable zvfs_timerfd_fd_vtable;

/* Convert a time to ticks. Rounding tv_nsec up is right for a negative time too, since tv_nsec is
 * never negative.
 */
static int64_t timespec_to_ticks(const struct timespec *ts)
{
	const int64_t sec_max = TICKS_MAX / CONFIG_SYS_CLOCK_TICKS_PER_SEC;
	int64_t sec = clamp((int64_t)ts->tv_sec, -sec_max, sec_max);

	return sec * CONFIG_SYS_CLOCK_TICKS_PER_SEC + (int64_t)k_ns_to_ticks_ceil64(ts->tv_nsec);
}

static bool time_is_valid(const struct timespec *ts)
{
	return (ts->tv_sec >= 0) && timespec_is_valid(ts);
}

/* Wake all threads that poll the file descriptor. A signal wakes one thread each time that it is
 * raised. No thread starts to wait while it is raised, so that the loop ends. The lock must be
 * held.
 */
static void zvfs_timerfd_raise(struct zvfs_timerfd *tfd)
{
	do {
		(void)k_poll_signal_raise(&tfd->read_sig, 0);
	} while (!sys_dlist_is_empty(&tfd->read_sig.poll_events));
}

/* Wake a thread that is blocked in a read, and let the threads that were woken run. The lock must
 * not be held.
 */
static void zvfs_timerfd_wake(struct zvfs_timerfd *tfd)
{
	k_sem_give(&tfd->read_sem);
	k_reschedule();
}

static void zvfs_timerfd_expired(struct k_timer *timer)
{
	struct zvfs_timerfd *tfd = CONTAINER_OF(timer, struct zvfs_timerfd, timer);

	K_SPINLOCK(&tfd->lock) {
		tfd->cnt++;
		tfd->remaining_max = K_TICK_MAX;
		zvfs_timerfd_raise(tfd);
	}

	k_sem_give(&tfd->read_sem);
}

/* Start the timer. An expiration that has already passed is counted here. The lock must be held,
 * also to prevent a delay between reading the clock and starting the timer.
 */
static void zvfs_timerfd_start(struct zvfs_timerfd *tfd, int flags, const struct timespec *value)
{
	const k_timeout_t period = K_TICKS(tfd->period);
	struct timespec start = *value;
	int64_t expiry;
	int64_t now;

	if ((flags & ZVFS_TFD_TIMER_ABSTIME) == 0) {
		tfd->remaining_max = timespec_to_ticks(&start);
		k_timer_start(&tfd->timer, K_TICKS(tfd->remaining_max), period);
		return;
	}

	tfd->remaining_max = K_TICK_MAX;

	if (tfd->clockid == SYS_CLOCK_REALTIME) {
		struct timespec offset;

		sys_clock_getrtoffset(&offset);
		if (!timespec_sub(&start, &offset)) {
			start = SYS_TIMESPEC_FOREVER;
		}
	}

	now = k_uptime_ticks();
	expiry = timespec_to_ticks(&start);

	if (expiry <= now) {
		tfd->cnt = 1;
		zvfs_timerfd_raise(tfd);

		if (tfd->period == 0) {
			return;
		}

		tfd->cnt += (now - expiry) / tfd->period;
		expiry = now + tfd->period - (now - expiry) % tfd->period;
	}

	k_timer_start(&tfd->timer, K_TIMEOUT_ABS_TICKS(expiry), period);
}

/* Get the timer that a file descriptor refers to, with the mutex of the file descriptor locked */
static struct zvfs_timerfd *zvfs_timerfd_lock_fd(int fd)
{
	struct zvfs_timerfd *tfd;
	struct k_mutex *fd_lock;

	tfd = zvfs_get_fd_obj(fd, &zvfs_timerfd_fd_vtable, EINVAL);
	if (tfd == NULL) {
		return NULL;
	}

	fd_lock = tfd->fd_lock;
	(void)k_mutex_lock(fd_lock, K_FOREVER);

	if (!tfd->in_use || (tfd->fd_lock != fd_lock)) {
		/* closed while this thread was waiting for the mutex */
		k_mutex_unlock(fd_lock);
		errno = EBADF;
		return NULL;
	}

	return tfd;
}

static void zvfs_timerfd_get(struct zvfs_timerfd *tfd, struct zvfs_itimerspec *value)
{
	k_ticks_t remaining;

	K_SPINLOCK(&tfd->lock) {
		/* the kernel adds a tick to a relative time, for the tick in progress */
		remaining = min(k_timer_remaining_ticks(&tfd->timer), tfd->remaining_max);
	}

	timespec_from_timeout(K_TICKS(remaining), &value->it_value);
	value->it_interval = tfd->interval;
}

static ssize_t zvfs_timerfd_read_op(void *obj, void *buf, size_t sz)
{
	struct zvfs_timerfd *tfd = obj;
	struct k_mutex *fd_lock = tfd->fd_lock;
	const uint32_t generation = tfd->generation;
	const bool nonblock = (tfd->flags & ZVFS_TFD_NONBLOCK) != 0;
	uint64_t cnt = 0;

	if (sz < sizeof(cnt)) {
		errno = EINVAL;
		return -1;
	}

	if (buf == NULL) {
		errno = EFAULT;
		return -1;
	}

	while (true) {
		bool closed = false;

		K_SPINLOCK(&tfd->lock) {
			if (!tfd->in_use || (tfd->generation != generation)) {
				closed = true;
				K_SPINLOCK_BREAK;
			}

			cnt = tfd->cnt;
			tfd->cnt = 0;
			k_poll_signal_reset(&tfd->read_sig);
		}

		if (closed) {
			/* let the next thread that is blocked in a read see it */
			k_sem_give(&tfd->read_sem);
			errno = EBADF;
			return -1;
		}

		if (cnt > 0) {
			(void)memcpy(buf, &cnt, sizeof(cnt));
			return sizeof(cnt);
		}

		if (nonblock) {
			errno = EAGAIN;
			return -1;
		}

		/* Let other threads use, and close, the file descriptor. The semaphore keeps an
		 * expiration that happens before this thread waits for it.
		 */
		k_mutex_unlock(fd_lock);
		(void)k_sem_take(&tfd->read_sem, K_FOREVER);
		(void)k_mutex_lock(fd_lock, K_FOREVER);
	}
}

static ssize_t zvfs_timerfd_write_op(void *obj, const void *buf, size_t sz)
{
	ARG_UNUSED(obj);
	ARG_UNUSED(buf);
	ARG_UNUSED(sz);

	errno = EINVAL;
	return -1;
}

static int zvfs_timerfd_close_op(void *obj)
{
	struct zvfs_timerfd *tfd = obj;

	if (!tfd->in_use) {
		errno = EBADF;
		return -1;
	}

	/* Also waits for the end of an expiry function that runs on another CPU */
	(void)k_timer_cleanup(&tfd->timer);

	K_SPINLOCK(&tfd->lock) {
		tfd->generation++;
		tfd->cnt = 0;
		zvfs_timerfd_raise(tfd);
	}

	/* Wake all threads that are blocked in a read, and the next one that is about to wait */
	k_sem_reset(&tfd->read_sem);
	k_sem_give(&tfd->read_sem);

	SYS_SEM_LOCK(&tfds_lock) {
		tfd->in_use = false;
	}

	k_reschedule();

	return 0;
}

static int zvfs_timerfd_set_ticks(struct zvfs_timerfd *tfd, const uint64_t *ticks)
{
	if (ticks == NULL) {
		errno = EFAULT;
		return -1;
	}

	if (*ticks == 0) {
		errno = EINVAL;
		return -1;
	}

	K_SPINLOCK(&tfd->lock) {
		tfd->cnt = *ticks;
		zvfs_timerfd_raise(tfd);
	}

	zvfs_timerfd_wake(tfd);

	return 0;
}

static int zvfs_timerfd_ioctl_op(void *obj, unsigned int request, va_list args)
{
	struct zvfs_timerfd *tfd = obj;

	switch (request) {
	case ZFD_IOCTL_SET_LOCK:
		tfd->fd_lock = va_arg(args, struct k_mutex *);
		return 0;

	case ZFD_IOCTL_STAT:
		/* as on Linux: no file type, readable and writable by the owner */
		*va_arg(args, struct zvfs_stat *) = (struct zvfs_stat){.mode = BIT(8) | BIT(7)};
		return 0;

	case ZVFS_F_GETFL:
		return ZVFS_O_RDWR | tfd->flags;

	case ZVFS_F_SETFL:
		/* the other flags cannot be changed, and are ignored as on Linux */
		tfd->flags = va_arg(args, int) & ZVFS_TFD_NONBLOCK;
		return 0;

	case ZVFS_TFD_IOC_SET_TICKS:
		return zvfs_timerfd_set_ticks(tfd, va_arg(args, const uint64_t *));

	default:
		errno = EOPNOTSUPP;
		return -1;
	}
}

static int zvfs_timerfd_poll_prepare_op(void *obj, struct zvfs_pollfd *pfd,
					struct k_poll_event **pev, struct k_poll_event *pev_end)
{
	struct zvfs_timerfd *tfd = obj;

	if (!tfd->in_use) {
		return -EBADF;
	}

	if ((pfd->events & ZVFS_POLLIN) != 0) {
		if (*pev == pev_end) {
			return -ENOMEM;
		}

		k_poll_event_init(*pev, K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY,
				  &tfd->read_sig);
		(*pev)++;
	}

	return 0;
}

static int zvfs_timerfd_poll_update_op(void *obj, struct zvfs_pollfd *pfd,
				       struct k_poll_event **pev)
{
	struct zvfs_timerfd *tfd = obj;
	uint64_t cnt = 0;

	if ((pfd->events & ZVFS_POLLIN) != 0) {
		(*pev)++;
	}

	if (!tfd->in_use) {
		/* closed while this thread was waiting */
		pfd->revents = ZVFS_POLLNVAL;
		return 0;
	}

	if ((pfd->events & ZVFS_POLLIN) == 0) {
		return 0;
	}

	K_SPINLOCK(&tfd->lock) {
		cnt = tfd->cnt;
	}

	if (cnt == 0) {
		/* If another thread was faster to read the expiration, wait for the next one */
		return -EAGAIN;
	}

	pfd->revents |= ZVFS_POLLIN;

	return 0;
}

static const struct fd_op_vtable zvfs_timerfd_fd_vtable = {
	.read = zvfs_timerfd_read_op,
	.write = zvfs_timerfd_write_op,
	.close = zvfs_timerfd_close_op,
	.ioctl = zvfs_timerfd_ioctl_op,
	.poll_prepare = zvfs_timerfd_poll_prepare_op,
	.poll_update = zvfs_timerfd_poll_update_op,
};

int zvfs_timerfd(int clockid, int flags)
{
	struct zvfs_timerfd *tfd = NULL;
	int fd;

	if (((clockid != SYS_CLOCK_REALTIME) && (clockid != SYS_CLOCK_MONOTONIC)) ||
	    ((flags & ~ZVFS_TFD_NONBLOCK) != 0)) {
		errno = EINVAL;
		return -1;
	}

	fd = zvfs_reserve_fd();
	if (fd < 0) {
		return -1;
	}

	SYS_SEM_LOCK(&tfds_lock) {
		ARRAY_FOR_EACH(tfds, i) {
			if (!tfds[i].in_use) {
				tfd = &tfds[i];
				tfd->in_use = true;
				break;
			}
		}
	}

	if (tfd == NULL) {
		zvfs_free_fd(fd);
		errno = ENOMEM;
		return -1;
	}

	k_timer_init(&tfd->timer, zvfs_timerfd_expired, NULL);

	K_SPINLOCK(&tfd->lock) {
		tfd->cnt = 0;
		tfd->clockid = clockid;
		tfd->flags = flags;
		tfd->interval = (struct timespec){0};
		tfd->period = 0;
		tfd->remaining_max = 0;
		k_poll_signal_reset(&tfd->read_sig);
	}

	zvfs_finalize_fd(fd, tfd, &zvfs_timerfd_fd_vtable);

	return fd;
}

int zvfs_timerfd_read(int fd, uint64_t *value)
{
	if (zvfs_get_fd_obj(fd, &zvfs_timerfd_fd_vtable, EINVAL) == NULL) {
		return -1;
	}

	return (zvfs_read(fd, value, sizeof(*value), NULL) < 0) ? -1 : 0;
}

int zvfs_timerfd_gettime(int fd, struct zvfs_itimerspec *curr_value)
{
	struct zvfs_timerfd *tfd;

	if (curr_value == NULL) {
		errno = EFAULT;
		return -1;
	}

	tfd = zvfs_timerfd_lock_fd(fd);
	if (tfd == NULL) {
		return -1;
	}

	zvfs_timerfd_get(tfd, curr_value);

	k_mutex_unlock(tfd->fd_lock);

	return 0;
}

int zvfs_timerfd_settime(int fd, int flags, const struct zvfs_itimerspec *new_value,
			 struct zvfs_itimerspec *old_value)
{
	struct zvfs_timerfd *tfd;
	struct zvfs_itimerspec value;
	bool expired = false;

	if (new_value == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* old_value may point to the same object */
	value = *new_value;

	if (((flags & ~ZVFS_TFD_TIMER_ABSTIME) != 0) || !time_is_valid(&value.it_value) ||
	    !time_is_valid(&value.it_interval)) {
		errno = EINVAL;
		return -1;
	}

	tfd = zvfs_timerfd_lock_fd(fd);
	if (tfd == NULL) {
		return -1;
	}

	if (old_value != NULL) {
		zvfs_timerfd_get(tfd, old_value);
	}

	/* Also waits for the end of an expiry function that runs on another CPU, which would
	 * otherwise count an expiration of the old setting for the new one.
	 */
	(void)k_timer_cleanup(&tfd->timer);
	k_timer_init(&tfd->timer, zvfs_timerfd_expired, NULL);

	K_SPINLOCK(&tfd->lock) {
		tfd->cnt = 0;
		tfd->interval = value.it_interval;
		tfd->period = timespec_to_ticks(&value.it_interval);
		k_poll_signal_reset(&tfd->read_sig);

		if ((value.it_value.tv_sec != 0) || (value.it_value.tv_nsec != 0)) {
			zvfs_timerfd_start(tfd, flags, &value.it_value);
			expired = tfd->cnt > 0;
		}
	}

	if (expired) {
		zvfs_timerfd_wake(tfd);
	}

	k_mutex_unlock(tfd->fd_lock);

	return 0;
}

/* The objects that a thread can wait for are initialized only once, because a thread may still
 * use them for a moment after another one closed the file descriptor.
 */
static int zvfs_timerfd_init(void)
{
	ARRAY_FOR_EACH(tfds, i) {
		(void)k_sem_init(&tfds[i].read_sem, 0, 1);
		k_poll_signal_init(&tfds[i].read_sig);
	}

	return 0;
}

SYS_INIT(zvfs_timerfd_init, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_OBJECTS);
