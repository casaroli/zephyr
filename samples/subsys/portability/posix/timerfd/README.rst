.. zephyr:code-sample:: posix-timerfd
   :name: timerfd_create()

   Use ``timerfd_create()`` to create a file descriptor for timer notification.

Overview
********

This sample creates a timer with ``timerfd_create()``, the same function as on Linux, and sets it to
expire every second. A read of its file descriptor blocks until the timer expires, and returns how
many times it expired since the last read. The sample prints this number to the console.

Building and Running
********************

This project outputs to the console. It can be built and executed on QEMU as follows:

.. zephyr-app-commands::
   :zephyr-app: samples/subsys/portability/posix/timerfd
   :host-os: unix
   :board: qemu_x86
   :goals: run
   :compact:

For comparison, to build directly for your host OS if it is Linux:

.. code-block:: console

   cd samples/subsys/portability/posix/timerfd
   make -f Makefile.host

The make output file will be located in samples/subsys/portability/posix/timerfd/build.

Sample Output
=============

.. code-block:: console

    Timer expired 1 times
    Timer expired 3 times
    Timer closed
