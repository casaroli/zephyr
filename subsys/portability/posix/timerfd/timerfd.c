/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stddef.h>
#include <time.h>

#include <zephyr/posix/sys/timerfd.h>
#include <zephyr/sys/clock.h>
#include <zephyr/zvfs/timerfd.h>

int timerfd_create(int clockid, int flags)
{
	return zvfs_timerfd(sys_clock_from_clockid(clockid), flags);
}

int timerfd_gettime(int fd, struct itimerspec *curr_value)
{
	struct zvfs_itimerspec curr;

	if (curr_value == NULL) {
		errno = EFAULT;
		return -1;
	}

	if (zvfs_timerfd_gettime(fd, &curr) < 0) {
		return -1;
	}

	curr_value->it_interval = curr.it_interval;
	curr_value->it_value = curr.it_value;

	return 0;
}

int timerfd_settime(int fd, int flags, const struct itimerspec *new_value,
		    struct itimerspec *old_value)
{
	struct zvfs_itimerspec new;
	struct zvfs_itimerspec old;

	if (new_value == NULL) {
		errno = EFAULT;
		return -1;
	}

	new.it_interval = new_value->it_interval;
	new.it_value = new_value->it_value;

	if (zvfs_timerfd_settime(fd, flags, &new, (old_value == NULL) ? NULL : &old) < 0) {
		return -1;
	}

	if (old_value != NULL) {
		old_value->it_interval = old.it_interval;
		old_value->it_value = old.it_value;
	}

	return 0;
}
