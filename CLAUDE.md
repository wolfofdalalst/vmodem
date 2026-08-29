# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project status

The driver (`atmodem.c` + `Makefile`) is written and implements all P0 and P1 requirements from the PRD. It has been built, loaded, exercised through the full command set via `test/atmodem_test.sh`, and unloaded cleanly on the dev machine (Arch Linux, `linux-lts` 6.18) with no kernel warnings — see the command reference and verification steps in `README.md`. The `.gitignore` is set up for out-of-tree kernel module builds (`*.ko`, `*.mod*`, `.tmp_versions/`, `Module.symvers`, `modules.order`, etc.), matching the layout used: a standard kbuild `Makefile` + `.c` sources in the repo root, built against the host's kernel headers.

## What this project is

A proof-of-concept Linux kernel module (`vmodem` / `atmodem`) that emulates a serial AT-command modem as a character device at `/dev/atmodem0`. It's a toy model of the register → connect lifecycle a real modem exposes over AT commands — built to demonstrate character-device driver mechanics (registration, file ops, kernel-space state), not for production use.

Full requirements live in [`docs/PRD.md`](docs/PRD.md) — read it before implementing driver behavior; the summary below is a shorthand, not a replacement.

## Intended architecture

- **Character device**: registers via `alloc_chrdev_region`/`cdev_add` (or `register_chrdev`), exposes one fixed node `/dev/atmodem0` (via device class + `udev`, or documented manual `mknod` — no multi-instance support).
- **State machine**: `SEARCHING → REGISTERED → CONNECTED`, driven entirely by AT commands processed in `write()`/`read()`:
  - `SEARCHING` is the initial state on module load; a kernel timer auto-transitions it to `REGISTERED` after a short fixed delay (simulates network search — no external input needed).
  - `ATD<number>` moves `REGISTERED → CONNECTED` (`CONNECT`); fails with `NO CARRIER` if still `SEARCHING`.
  - `ATH` moves `CONNECTED → REGISTERED`.
- **Command protocol**: `write()` stores the last AT command string (e.g. `"AT+CSQ\r\n"`); the following `read()` returns the state-appropriate response formatted like a real modem (`\r\nOK\r\n`, `\r\nERROR\r\n`, `\r\nCONNECT\r\n`, `\r\nNO CARRIER\r\n`). Unrecognized commands must not crash the module — they resolve to `ERROR`.
- **Required commands (P0)**: `AT` (liveness, any state), `AT+CREG?` (registration state), `AT+CSQ` (signal quality, only meaningful once `REGISTERED`), `ATD<number>`, `ATH`.
- **P1 (implemented)**: `ATI`/`AT+CGMI` fake identity strings, a `/proc/atmodem` state-inspection entry, an `ATMODEM_IOC_RESET` ioctl to force-reset the state machine.
- State resets to default (`SEARCHING`) on every module load — no persistence across reload/reboot.

## Safety notes for development

- Kernel bugs here can still crash or hang the whole machine. This project is developed and tested directly on the primary Arch Linux dev machine (not a VM/spare Pi) — that's a deliberate call the user has made, not an oversight, so don't reintroduce a "VM only" requirement. Treat every `insmod`/`rmmod` cycle with real caution anyway: save work first, expect the occasional reboot, and check `sudo dmesg` after every load/unload.
- Loading this unsigned out-of-tree module taints the kernel and logs a one-time `dmesg` notice (`loading out-of-tree module taints kernel` / `module verification failed: signature and/or required key missing`) — expected, not a bug.
- The `copy_to_user()`/`copy_from_user()` boundary in `read()`/`write()` is the most likely source of bugs — treat buffer bounds and user-pointer validation as carefully as the AT-command parsing logic itself.

## Git conventions

- Do not add a `Co-Authored-By: Claude` trailer (or similar AI-attribution trailer) to commit messages in this repo.

## Expected commands

Standard out-of-tree kbuild flow (verified working against `linux-lts-headers` on Arch):
```
make                                   # build atmodem.ko against the running kernel (linux-lts-headers)
sudo insmod atmodem.ko                 # load; creates /dev/atmodem0 and /proc/atmodem
sudo dmesg | tail -n 50                # check for load/unload warnings or oopses (needs sudo: kernel.dmesg_restrict=1)
sudo ./test/atmodem_test.sh            # runs the full P0+P1 command sequence and prints responses
sudo rmmod atmodem                     # unload
make clean
```
Prefer running `test/atmodem_test.sh` over manually issuing commands via `echo`/`cat` — the device only allows one opener at a time, and separate `echo`/`cat` invocations each `open()` and `close()` the device, losing the shared read/write state the script's single held-open fd preserves. The ioctl reset needs `test/atmodem_reset` built first: `gcc -o test/atmodem_reset test/atmodem_reset.c`.
