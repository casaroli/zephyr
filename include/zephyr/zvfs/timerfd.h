/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ZVFS timer file descriptors.
 * @ingroup zvfs_timerfd
 */

#ifndef ZEPHYR_INCLUDE_ZVFS_TIMERFD_H_
#define ZEPHYR_INCLUDE_ZVFS_TIMERFD_H_

#include <stdint.h>
#include <time.h>

#include <zephyr/sys/clock.h>
#include <zephyr/sys/fdtable.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup zvfs_timerfd ZVFS timer file descriptors
 * @ingroup clock_apis
 * @since 4.6
 * @version 0.1.0
 *
 * Timers that report their expirations through a file descriptor, so that a thread can wait for
 * them with zvfs_read(), zvfs_poll() or zvfs_select(), together with other file descriptors. They
 * follow the behavior of `timerfd_create(2)` on Linux.
 *
 * A read returns the number of expirations since the last read, or since the timer was set, as a
 * `uint64_t`, and needs a buffer of at least 8 bytes. If there are none, it blocks, or fails with
 * `EAGAIN` if the file descriptor is non-blocking. The file descriptor is readable while there
 * are expirations to read.
 *
 * Times are rounded up to the next system clock tick. An interval that is not a multiple of a
 * tick is therefore longer than requested.
 *
 * These functions must be called from a thread in supervisor mode.
 *
 * @{
 */

/** Make reads fail with `EAGAIN` instead of waiting for an expiration. */
#define ZVFS_TFD_NONBLOCK ZVFS_O_NONBLOCK

/** Interpret the initial expiration as an absolute time on the clock of the timer. */
#define ZVFS_TFD_TIMER_ABSTIME SYS_TIMER_ABSTIME

/**
 * ioctl() request that sets the number of expirations and wakes the threads that wait for one.
 * The argument is a pointer to a `uint64_t`, which must not be 0. This is the Linux request code.
 */
#define ZVFS_TFD_IOC_SET_TICKS 0x40085400

/** Setting of a timer, equivalent to `struct itimerspec`, which only POSIX defines. */
struct zvfs_itimerspec {
	/** Time between expirations, zero for a timer that expires once. */
	struct timespec it_interval;
	/** Time of the first expiration, zero for a disarmed timer. */
	struct timespec it_value;
};

/**
 * @brief Create a timer and a file descriptor that refers to it.
 *
 * The timer is created disarmed. Closing the file descriptor stops the timer. A thread that is
 * blocked in a read of the file descriptor at that time fails with `EBADF`.
 *
 * @param clockid Clock of the timer, @ref SYS_CLOCK_MONOTONIC or @ref SYS_CLOCK_REALTIME.
 * @param flags 0 or @ref ZVFS_TFD_NONBLOCK.
 *
 * @return File descriptor on success, or -1 with `errno` set to:
 *         - `EINVAL`: @p clockid or @p flags is not valid.
 *         - `ENOMEM`: all @kconfig{CONFIG_ZVFS_TIMERFD_MAX} timers are in use.
 *         - `ENFILE`: the file descriptor table is full.
 */
int zvfs_timerfd(int clockid, int flags);

/**
 * @brief Read the number of expirations of a timer.
 *
 * Equivalent to zvfs_read() with a buffer of 8 bytes.
 *
 * @param fd File descriptor returned by zvfs_timerfd().
 * @param[out] value Number of expirations, at least 1.
 *
 * @return 0 on success, or -1 with `errno` set to:
 *         - `EAGAIN`: there is no expiration to read and @p fd is non-blocking.
 *         - `EBADF`: @p fd is not open, or was closed during the call.
 *         - `EFAULT`: @p value is `NULL`.
 *         - `EINVAL`: @p fd does not refer to a timer.
 */
int zvfs_timerfd_read(int fd, uint64_t *value);

/**
 * @brief Get the setting of a timer.
 *
 * @param fd File descriptor returned by zvfs_timerfd().
 * @param[out] curr_value Time until the next expiration, or zero if the timer is disarmed, also
 *                        if it was set with an absolute time, and the interval of the timer.
 *
 * @return 0 on success, or -1 with `errno` set to:
 *         - `EBADF`: @p fd is not open.
 *         - `EFAULT`: @p curr_value is `NULL`.
 *         - `EINVAL`: @p fd does not refer to a timer.
 */
int zvfs_timerfd_gettime(int fd, struct zvfs_itimerspec *curr_value);

/**
 * @brief Arm or disarm a timer.
 *
 * Replaces the previous setting and discards the expirations that were not read.
 *
 * An absolute time that has already passed expires at once. With an interval, the expirations
 * since that time are counted too. An absolute time on @ref SYS_CLOCK_REALTIME is converted when
 * the timer is set: setting the clock later does not move the expiration.
 *
 * @param fd File descriptor returned by zvfs_timerfd().
 * @param flags 0 for a relative time, or @ref ZVFS_TFD_TIMER_ABSTIME.
 * @param new_value New setting. The timer is disarmed if `it_value` is zero.
 * @param[out] old_value Previous setting, as from zvfs_timerfd_gettime(). May be `NULL`.
 *
 * @return 0 on success, or -1 with `errno` set to:
 *         - `EBADF`: @p fd is not open.
 *         - `EFAULT`: @p new_value is `NULL`.
 *         - `EINVAL`: @p flags or @p new_value is not valid, or @p fd does not refer to a timer.
 */
int zvfs_timerfd_settime(int fd, int flags, const struct zvfs_itimerspec *new_value,
			 struct zvfs_itimerspec *old_value);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_ZVFS_TIMERFD_H_ */
