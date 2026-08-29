# Architecture

How `atmodem.c` is put together and why, for anyone extending or studying
it. See [`docs/CONCEPTS.md`](CONCEPTS.md) for background on the individual
kernel APIs named below, and [`docs/PRD.md`](PRD.md) for the requirements
this design satisfies.

## Module lifecycle

Registering a character device is a multi-step handshake, and `atmodem_init()`
performs it in this order:

```
alloc_chrdev_region()   -- reserve a (major, minor) device number
        |
cdev_init() + cdev_add() -- attach atmodem_fops, make the device live
        |                   to the kernel's dispatch table
class_create()          -- a device *class*, so udev knows to make a node
        |
device_create()         -- actually creates /dev/atmodem0 via udev
        |
proc_create()           -- adds /proc/atmodem (independent of the above)
        |
timer_setup() + mod_timer()  -- arms the SEARCHING -> REGISTERED timer
```

`atmodem_exit()` runs the same steps in reverse: cancel the timer first
(so no callback can fire into state that's about to be torn down), then
remove the proc entry, destroy the device and class, delete the cdev,
and finally release the device-number region.

Every init step that can fail has a matching `err_*` label that unwinds
only the steps that already succeeded (`atmodem.c:299-360`) — a standard
kernel pattern: goto-based cleanup in reverse acquisition order, since C
has no destructors to do this automatically.

## The state machine

```
SEARCHING --(reg timer, ~3s)--> REGISTERED --(ATD<number>)--> CONNECTED
                                     ^                              |
                                     +-----------(ATH)--------------+
```

Two independent paths mutate `atmodem_state`:

- **The write path** (`atmodem_write` → `atmodem_process_command`) — runs
  in process context, under whatever syscall issued the `write()`.
- **The timer callback** (`atmodem_reg_timer_cb`) — runs in **softirq
  context**, asynchronously, with no relation to any process that happens
  to have the device open.

Because state is shared between a context that can block (process context)
and one that never can (softirq), it's guarded by a spinlock rather than a
sleeping lock — see "Why a spinlock, not a mutex" below.

## Command dispatch

`atmodem_process_command()` is one long `if`/`else if` chain over the
upper-cased, trimmed command string. Every branch:

1. Reads `atmodem_state` (already snapshotted into `st` under the lock).
2. Optionally transitions `atmodem_state`.
3. Formats a response into a local `resp[]` buffer with `snprintf` (never
   raw `sprintf` — the response is attacker-influenced-length-adjacent
   even though this POC only runs one trusted local device).
4. Falls through to `atmodem_set_response_locked()`, which copies `resp`
   into the single shared `atmodem_resp` buffer that the next `read()`
   drains from.

Unrecognized commands hit the trailing `else` and get `ERROR` — there is
no code path that leaves the response buffer unset or lets an unknown
command crash the module.

## Concurrency model

**Why a spinlock, not a mutex.** `atmodem_reg_timer_cb()` runs in softirq
context, and code in that context must never block. A mutex can put the
calling thread to sleep if it's contended; a spinlock just busy-waits, so
it's the only lock type safe to take from a timer callback. Since the
timer and the syscall paths share `atmodem_state`, both must use the same
lock class, so the syscall paths use the spinlock too (`spin_lock_irqsave`,
not plain `spin_lock`, because the timer can fire on the same CPU as an
interrupt).

**Why `copy_to_user`/`copy_from_user` happen outside the lock.** These
calls can page-fault on the user buffer and, on fault, the kernel may need
to block to bring the page in — which is exactly what's forbidden while
holding a spinlock. `atmodem_read()` therefore takes the lock only to
snapshot the response into a local kernel-stack buffer, releases it, *then*
calls `copy_to_user()`, then re-takes the lock only to advance the read
position (`atmodem.c:259-288`). The general rule this follows: **never
sleep (or do anything that might) while holding a spinlock.**

**Why one opener at a time.** `atmodem_is_open` is a plain `atomic_t`
toggled with `atomic_cmpxchg()` in `atmodem_open()`/`atmodem_release()` —
cheaper than a lock for a single yes/no flag, and it mirrors how a real
serial port behaves: exclusive to one session, so two processes can't
race each other's AT commands against the same state machine.

## The `/proc/atmodem` entry

Uses the `seq_file` helper (`single_open()`/`seq_read()`/`seq_lseek()`/
`single_release()`) rather than a hand-rolled `read()` with manual position
tracking — the same read-position bookkeeping that `atmodem_read()` above
has to do by hand for `/dev/atmodem0` is exactly what `seq_file` exists to
avoid reimplementing for a small, self-contained text report like "the
current state, one line."

## The ioctl reset

`ATMODEM_IOC_RESET` is defined locally in `atmodem.c` with `_IO()`, rather
than in a separate `include/uapi/` header — normal practice for a driver
with a real userspace consumer that needs the constant, but overkill for
a single-command POC where `test/atmodem_reset.c` just duplicates the
`#define`. A production driver would put shared ioctl numbers in a header
both kernel and userspace code `#include`.

## Version-compatibility shims

Two kernel APIs used here changed shape across the versions this module
might be built on:

- `class_create()` dropped its `owner` (`struct module *`) argument in
  Linux 6.4 — kept for reference counting in older kernels, made
  unnecessary by later refactoring of how modules pin their own classes.
- `del_timer_sync()` was renamed `timer_delete_sync()` in Linux 6.9 as
  part of a broader timer-API naming cleanup; the old name still worked
  as a deprecated alias for a while, but the shim avoids relying on that.

Both are handled with a version-gated macro (`atmodem.c:45-57`) rather
than `#ifdef`-ing the call sites themselves — one clear place documents
*what* changed and *when*, and every call site stays a plain function call.
This is a small-scale example of a pattern the real kernel tree uses
constantly: driver code has to track core API churn across the versions
it supports.
