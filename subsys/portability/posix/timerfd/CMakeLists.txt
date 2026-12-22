# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

if(NOT CONFIG_TC_PROVIDES_TIMERFD)
  zephyr_library()
  zephyr_library_sources(timerfd.c)
  # struct itimerspec
  zephyr_library_compile_options(-U_POSIX_C_SOURCE -D_POSIX_C_SOURCE=200809L)
endif()
