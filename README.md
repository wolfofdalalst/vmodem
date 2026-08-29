# vmodem

A proof-of-concept Linux kernel module (`atmodem`) that emulates a serial
AT-command modem as a character device, `/dev/atmodem0`. It's a toy model
of the register → connect lifecycle a real modem exposes over AT commands,
built to demonstrate character-device driver mechanics — not for
production use.

Full requirements: [`docs/PRD.md`](docs/PRD.md). How it's built and why:
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md). New to kernel-space
concepts like `cdev`, spinlocks, or `copy_to_user`? Start with
[`docs/CONCEPTS.md`](docs/CONCEPTS.md).

> **Safety:** kernel bugs here can crash or hang the whole machine.
> Verified below on Arch Linux (`linux-lts` 6.18) directly, but treat every
> `insmod`/`rmmod` cycle with real caution regardless of machine — save
> your work first, and expect the occasional reboot if something goes
> wrong.

## State machine

```
SEARCHING --(3s timer)--> REGISTERED --(ATD<number>)--> CONNECTED
                              ^                              |
                              +---------------(ATH)----------+
```

State resets to `SEARCHING` on every module load (no persistence across
reload/reboot), or on demand via the `ATMODEM_IOC_RESET` ioctl.

## Build / load / unload

Requires kernel headers matching the running kernel and standard build
tooling:

```sh
sudo pacman -S --needed base-devel linux-lts-headers   # Arch, if running linux-lts
# sudo apt install build-essential linux-headers-$(uname -r)   # Debian/Ubuntu

make                        # build atmodem.ko
sudo insmod atmodem.ko      # load; creates /dev/atmodem0 and /proc/atmodem
sudo dmesg | tail -n 20     # confirm clean load, no warnings/oopses
                            # (dmesg needs sudo on Arch: kernel.dmesg_restrict=1)

sudo rmmod atmodem          # unload
sudo dmesg | tail -n 20     # confirm clean unload

make clean                  # remove build artifacts
```

`/dev/atmodem0` is created via a device class (udev), so no manual `mknod`
is needed on a standard desktop/server distro. Match the headers package
to the kernel you're actually running — e.g. on Arch, `uname -r` reporting
`...-lts` means you need `linux-lts-headers`, not the plain `linux-headers`
package (which tracks the mainline kernel).

A clean load logs two expected, harmless lines the first time this
unsigned out-of-tree module is loaded each boot: `loading out-of-tree
module taints kernel` and `module verification failed: signature and/or
required key missing`. That's normal for any module without a signing key
enrolled — not a bug.

## Talking to it

Only one opener is allowed at a time (like a real serial port). Any tool
that writes a command then reads the response over the same open file
descriptor works — a raw `echo`/`cat` pair won't share state correctly
across two separate `open()` calls, so prefer the test script below, or
open the device with a single fd from your own tool (e.g. `exec 3<>/dev/atmodem0`
in bash).

## Demo / test script

```sh
gcc -o test/atmodem_reset test/atmodem_reset.c   # builds the ioctl helper
sudo ./test/atmodem_test.sh
```

`test/atmodem_test.sh` opens `/dev/atmodem0`, drives the full command
sequence below in order, and prints each command with its response —
this is also the demo recording referenced in the PRD.

## AT command reference

| Command | Meaning | Precondition | Example response |
|---|---|---|---|
| `AT` | Liveness check | any state | `\r\nOK\r\n` |
| `AT+CREG?` | Registration status | any state | `\r\n+CREG: 0,<0\|1>\r\n\r\nOK\r\n` |
| `AT+CSQ` | Signal quality | any state (meaningful once `REGISTERED`) | `\r\n+CSQ: <0-31\|99>,99\r\n\r\nOK\r\n` |
| `ATD<number>` | Dial | `REGISTERED` → `CONNECTED` | `\r\nCONNECT\r\n`; `\r\nNO CARRIER\r\n` if still `SEARCHING`; `\r\nERROR\r\n` if already `CONNECTED` |
| `ATH` | Hang up | `CONNECTED` → `REGISTERED` (no-op otherwise) | `\r\nOK\r\n` |
| `ATI` | Identify | any state | `\r\nVMODEM Virtual Modem v0.1\r\n\r\nOK\r\n` |
| `AT+CGMI` | Manufacturer ID | any state | `\r\nVMODEM\r\n\r\nOK\r\n` |
| *anything else* | — | — | `\r\nERROR\r\n` |

Unrecognized commands never crash the module — they always resolve to
`ERROR`.

## State inspection without read()

```sh
cat /proc/atmodem
# state: REGISTERED
```

## Force-reset the state machine

Repeats the demo without `rmmod`/`insmod`: resets state to `SEARCHING`
and re-arms the registration timer.

```sh
./test/atmodem_reset /dev/atmodem0
```

## Verified

Built and run end-to-end on Arch Linux, `linux-lts` 6.18.48-1-lts. Full
`dmesg` for a load → `test/atmodem_test.sh` → unload cycle, no warnings or
oopses:

```
[ 1426.345696] atmodem: loading out-of-tree module taints kernel.
[ 1426.345700] atmodem: module verification failed: signature and/or required key missing - tainting kernel
[ 1426.353222] atmodem: loaded, /dev/atmodem0 ready (state=SEARCHING)
[ 1429.961553] atmodem: unloaded
```

`test/atmodem_test.sh` output for the same run matched every response in
the command reference table above, including the post-reset `AT+CREG?`
confirming `SEARCHING`.
