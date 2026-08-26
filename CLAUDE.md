# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project status

This repo is a fresh scaffold — no driver source exists yet (only `README.md` and `.gitignore`). The `.gitignore` is already set up for out-of-tree kernel module builds (`*.ko`, `*.mod*`, `.tmp_versions/`, `Module.symvers`, `modules.order`, etc.), which fixes the expected layout: a standard kbuild `Makefile` + `.c` sources in the repo root, built against the host's kernel headers.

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
- **Nice-to-have (P1, only if time remains)**: `ATI`/`AT+CGMI` fake identity strings, a `/proc` or `/sys` state-inspection entry, an ioctl to force-reset the state machine.
- State resets to default (`SEARCHING`) on every module load — no persistence across reload/reboot.

## Safety notes for development

- Kernel bugs here can crash or hang the whole machine. Develop and test only on a disposable VM or spare Pi — never the primary machine. Snapshot the VM often.
- The `copy_to_user()`/`copy_from_user()` boundary in `read()`/`write()` is the most likely source of bugs — treat buffer bounds and user-pointer validation as carefully as the AT-command parsing logic itself.

## Git conventions

- Do not add a `Co-Authored-By: Claude` trailer (or similar AI-attribution trailer) to commit messages in this repo.

## Expected commands (once the Makefile exists)

Standard out-of-tree kbuild flow — verify against the actual `Makefile` once written:
```
make                                   # build atmodem.ko against the running kernel (linux-headers-$(uname -r))
sudo insmod atmodem.ko                 # load; should create /dev/atmodem0
sudo rmmod atmodem                     # unload
dmesg | tail -n 50                     # check for load/unload warnings or oopses
make clean
```
A userspace test script (bash or C, per the deliverables) drives the demo sequence of AT commands against `/dev/atmodem0` — check for it once added and prefer running it over manually issuing commands via `echo`/`cat`.
