# Concepts glossary

A plain-language reference to the kernel APIs `atmodem.c` uses, for anyone
coming from userspace C who hasn't written kernel code before. Each entry
says what it is, why this driver needs it, and where it appears. See
[`docs/ARCHITECTURE.md`](ARCHITECTURE.md) for how they fit together.

## Character device vs. block device

A **character device** is read/written as a stream of bytes with no
fixed block size or random-access seeking — a serial port, a keyboard, a
sensor. A **block device** (a disk) is read/written in fixed-size blocks
and supports efficient random access, and the kernel caches its I/O
differently. A modem talks byte-by-byte over AT commands, so it's
character, not block — hence `alloc_chrdev_region()`/`cdev_add()` rather
than the block-device registration APIs.

## `cdev` / `chrdev_region`

`dev_t` packs a device's major and minor numbers into one integer — the
major identifies the driver, the minor identifies which instance.
`alloc_chrdev_region()` asks the kernel to allocate one dynamically
(rather than hardcoding a major number, which risks colliding with
another driver). `struct cdev` is the kernel's internal object
representing "this device number maps to these file operations" —
`cdev_init()` wires it to `atmodem_fops`, and `cdev_add()` publishes it so
the number range is live. *Used in:* `atmodem_init()`, `atmodem.c:303-316`.

## `struct file_operations`

The dispatch table between syscalls and driver code: when userspace calls
`open()`/`read()`/`write()`/`ioctl()`/`close()` on `/dev/atmodem0`, the VFS
(virtual filesystem layer) looks up which function pointer in this struct
to call. `.owner = THIS_MODULE` stops the module from being unloaded while
a file descriptor referencing it is still open. *Used in:* `atmodem_fops`,
`atmodem.c:290-297`.

## `class_create()` / `device_create()` + udev

`cdev_add()` alone makes the device *addressable* by number, but doesn't
make a `/dev/atmodem0` node appear — that's userspace's job, driven by
udev listening for kernel device events. `class_create()` registers a
device class (a category udev can group and name devices by); `device_create()`
then emits the event that makes udev create the actual node with the name
you asked for. Skipping this pair means the device technically exists but
you'd have to `mknod` it yourself with the exact major/minor numbers.
*Used in:* `atmodem_init()`, `atmodem.c:318-331`.

## `spinlock_t` vs. `mutex`

Both protect a critical section from concurrent access, but they differ
in what happens on contention: a `mutex` puts the waiting thread to sleep
(cheap on CPU, but requires a schedulable context); a `spinlock_t` busy-
waits in a tight loop (wastes CPU while waiting, but works from contexts
that are *not allowed* to sleep — interrupt handlers, softirqs, timer
callbacks). This driver's registration timer runs in softirq context, so
its lock must be a spinlock, not a mutex — see the rest of this codebase
for the same reasoning. `spin_lock_irqsave()`/`spin_unlock_irqrestore()`
additionally disable/restore local interrupts, needed because an
interrupt handler on the *same* CPU could otherwise preempt a spinlock
holder and deadlock spinning for a lock its own CPU already holds.
*Used in:* `atmodem_lock`, throughout `atmodem.c`.

## `atomic_t` / `cmpxchg`

An `atomic_t` is an integer with hardware-guaranteed atomic read-modify-
write operations — no lock needed for simple counters/flags.
`atomic_cmpxchg(&v, old, new)` atomically checks "is `v` still `old`?" and,
if so, sets it to `new`, returning what it actually held; anyone else
racing the same operation only ever sees consistent results. This driver
uses one as a single-opener flag: `atomic_cmpxchg(&atmodem_is_open, 0, 1)`
succeeds (sets to 1) only if the device wasn't already open, closing the
race window a plain `if (open) fail; open = 1;` would have between the
check and the set. *Used in:* `atmodem_open()`/`atmodem_release()`,
`atmodem.c:87, 219-230`.

## `copy_to_user()` / `copy_from_user()`

Kernel and user space have separate address spaces; a kernel pointer
can't be dereferenced against a `__user` pointer directly — the two live
in different page tables, and a user process's memory can be paged out,
unmapped, or simply invalid (a buggy or malicious userspace program can
pass any pointer it likes). These functions validate the user address
range and safely copy across the boundary, returning nonzero on partial
or total failure — which is why every call site here checks the return
value and fails the syscall with `-EFAULT` rather than assuming success.
They can also **page-fault and sleep** internally to fault in user pages,
which is exactly why they must never be called while holding a spinlock
(see `docs/ARCHITECTURE.md`). *Used in:* `atmodem_write()`/`atmodem_read()`,
`atmodem.c:232-288`.

## `__user` annotation and sparse

`__user` is a no-op to the regular compiler but a marker for `sparse`, a
static checker built into the kernel build (`make C=1`). It flags any
place a `__user`-tagged pointer gets dereferenced directly instead of
going through `copy_to_user`/`copy_from_user` — catching a class of bug
that would otherwise only show up as a crash or security hole. *Used in:*
every function signature taking a user buffer, e.g. `atmodem_write(...,
const char __user *buf, ...)`.

## `timer_list` / `jiffies`

`jiffies` is the kernel's running tick counter — its increment rate (`HZ`)
is kernel-config-dependent, so real time comes from `msecs_to_jiffies()`
conversions, never raw arithmetic on `jiffies` and a millisecond constant.
`struct timer_list` plus `timer_setup()` registers a callback to fire once
a given jiffies deadline passes; `mod_timer()` (re)arms it. The callback
runs in **softirq context** — asynchronous, not tied to any process — which
is the reason the state it touches needs spinlock protection rather than
a sleeping lock. *Used in:* `atmodem_reg_timer`, `atmodem.c:149-157, 345-346`.

## procfs (`proc_create()` / `seq_file`)

`/proc` is a virtual filesystem that exposes kernel state as readable
"files" with no backing storage — reading one runs kernel code on demand
rather than reading disk blocks. `proc_create()` registers an entry;
`seq_file` (`single_open()`/`seq_read()`/`seq_lseek()`/`single_release()`)
is a helper for the common case of "generate a modest text report and let
the framework handle buffering, partial reads, and seek offsets" — reusing
it avoids re-implementing the same read-position bookkeeping the raw
`/dev/atmodem0` `read()` handler has to do by hand. *Used in:*
`atmodem_proc_show()`/`atmodem_proc_ops`, `atmodem.c:173-196`.

## `ioctl` and `_IO` macros

`ioctl()` is the escape hatch for device operations that don't fit
`read`/`write`/`open`/`close` — "do this specific thing," not "transfer
these bytes." Each command is an integer built with the `_IO()`/`_IOR()`/
`_IOW()`/`_IOWR()` macros, which encode a magic number (a per-driver
namespace, conventionally one ASCII letter), a sequence number, and (for
the `R`/`W`/`WR` variants) the size and direction of any data argument —
this encoding is how the kernel can validate `ioctl` calls generically
and how tools like `strace` can decode them. This driver defines exactly
one command, `ATMODEM_IOC_RESET = _IO('a', 0)` (no data transferred, just
a signal), and rejects anything else with `-ENOTTY`, the conventional
"no such ioctl" errno. *Used in:* `atmodem_ioctl()`, `atmodem.c:43,
198-217`.
