/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Timer file descriptors, as on Linux.
 * @ingroup zvfs_timerfd
 */

#ifndef ZEPHYR_INCLUDE_POSIX_SYS_TIMERFD_H_
#define ZEPHYR_INCLUDE_POSIX_SYS_TIMERFD_H_

#include <time.h>

#include <zephyr/zvfs/timerfd.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup zvfs_timerfd
 * @{
 */

/** Make reads fail with `EAGAIN` instead of waiting for an expiration. */
#define TFD_NONBLOCK ZVFS_TFD_NONBLOCK

/** Interpret the initial expiration as an absolute time on the clock of the timer. */
#define TFD_TIMER_ABSTIME ZVFS_TFD_TIMER_ABSTIME

/** ioctl() request to set the number of expirations, see @ref ZVFS_TFD_IOC_SET_TICKS. */
#define TFD_IOC_SET_TICKS ZVFS_TFD_IOC_SET_TICKS

struct itimerspec;

/**
 * @brief Create a timer and a file descriptor that refers to it.
 *
 * See `timerfd_create(2)` on Linux and zvfs_timerfd(). Unlike on Linux:
 *
 * - `CLOCK_BOOTTIME` and the alarm clocks are not supported.
 * - `TFD_CLOEXEC` is not defined, since there is no exec().
 * - Closing the file descriptor makes a read that is blocked in another thread fail with `EBADF`.
 *
 * @param clockid `CLOCK_MONOTONIC` or `CLOCK_REALTIME`.
 * @param flags 0 or @ref TFD_NONBLOCK.
 *
 * @return File descriptor on success, or -1 with `errno` set as by zvfs_timerfd().
 */
int timerfd_create(int clockid, int flags);

/**
 * @brief Get the setting of a timer.
 *
 * @param fd File descriptor returned by timerfd_create().
 * @param[out] curr_value Time until the next expiration, and the interval.
 *
 * @return 0 on success, or -1 with `errno` set as by zvfs_timerfd_gettime().
 */
int timerfd_gettime(int fd, struct itimerspec *curr_value);

/**
 * @brief Arm or disarm a timer.
 *
 * See `timerfd_settime(2)` on Linux and zvfs_timerfd_settime(). Unlike on Linux, setting
 * `CLOCK_REALTIME` does not affect a timer that is already armed. `TFD_TIMER_CANCEL_ON_SET`, which
 * reports such a change, is therefore not defined, and its value is refused with `EINVAL`.
 *
 * @param fd File descriptor returned by timerfd_create().
 * @param flags 0 or @ref TFD_TIMER_ABSTIME.
 * @param new_value New setting. The timer is disarmed if `it_value` is zero.
 * @param[out] old_value Previous setting. May be `NULL`.
 *
 * @return 0 on success, or -1 with `errno` set as by zvfs_timerfd_settime().
 */
int timerfd_settime(int fd, int flags, const struct itimerspec *new_value,
		    struct itimerspec *old_value);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_POSIX_SYS_TIMERFD_H_ */
