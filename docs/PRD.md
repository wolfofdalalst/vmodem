# PRD: AT-Command Modem Emulator — Linux Character Device Driver (POC)

## 1. Overview / Problem Statement

A proof-of-concept Linux kernel module that emulates a serial AT-command modem as a character device. It demonstrates the core mechanics of a device driver (registration, file operations, kernel-space state) and models the register → connect lifecycle a real modem exposes over AT commands. Directly relevant to "verifying modem software protocols/features" — this is a toy version of the exact thing the JD describes testing.

## 2. Goals

- A working, loadable kernel module registering a `/dev/atmodem0` character device
- Support for at least 4 AT commands with state-appropriate responses
- An internal state machine (searching → registered → connected → back to registered on hangup) driven entirely by those commands
- Fully self-contained: no external hardware, no real modem, buildable and testable directly on the dev machine
- Scoped as a few-day POC, not a production driver

## 3. Non-Goals

- No real serial/UART hardware integration — this is a virtual/simulated device only
- No actual network or cellular connectivity — the "connected" state is simulated, not backed by a real session
- No ioctl-based configuration in v1 — fixed command set and transitions only
- No persistence across reboots/reloads — state resets to default on every module load
- No multi-instance support — one fixed device node is enough for the POC

## 4. Target Environment

- Arch Linux, `linux-lts` kernel — developed and tested directly on the dev machine (a deliberate choice for this iteration; the earlier plan to isolate testing to a disposable VM/Pi was dropped once development moved off the original Windows machine onto this Linux box). Kernel bugs can still crash or hang the machine, so treat load/unload cycles with care regardless.
- Kernel headers matching the running kernel (`linux-lts-headers`, matched to `uname -r` — not the plain `linux-headers` package, which tracks the mainline kernel), `base-devel`, and standard `make` / `insmod` / `rmmod` / `dmesg` tooling.
- No additional hardware or paid tooling required.

## 5. Functional Requirements (P0 — must-have)

**R1. Module load/unload**

- Given the compiled `.ko`, when `insmod` runs, a character device is registered and `/dev/atmodem0` appears (via a device class or manual `mknod`).
- When `rmmod` runs, the device is cleanly unregistered with no warnings in `dmesg`.

**R2. Open/close**

- `open()` and `release()` file operations are implemented. Decide and document whether concurrent opens are allowed or rejected.

**R3. Write — accept AT commands**

- Writing a string like `"AT+CSQ\r\n"` is accepted via `write()` and stored for the next read.
- Unrecognized commands don't crash the module — they produce an `ERROR` response on the next read.

**R4. Read — return AT responses**

- Reading after a write returns the correct response for the last command, formatted the way real AT responses are (`\r\nOK\r\n` / `\r\nERROR\r\n`).

**R5. Command set + state machine**

State machine: `SEARCHING → REGISTERED → CONNECTED`, with `ATH` returning to `REGISTERED`.

- `AT` → `OK`, regardless of state (liveness check)
- `AT+CREG?` → current registration state (`0` = searching, `1` = registered)
- `AT+CSQ` → a fixed or pseudo-randomized signal value, only meaningful once `REGISTERED`
- `ATD<number>` → `REGISTERED → CONNECTED`; returns `CONNECT` on success, `NO CARRIER` if attempted while still `SEARCHING`
- `ATH` → `CONNECTED → REGISTERED`
- Acceptance: each response must reflect the current state correctly — e.g. `ATD` issued before registration must fail, not silently succeed.

**R6. Startup behavior**

- On load, state initializes to `SEARCHING` and auto-transitions to `REGISTERED` after a short fixed delay (kernel timer), simulating real modem network search without needing external input.

## 6. Nice-to-Have (P1 — only if time remains)

- `ATI` / `AT+CGMI` returning a fake manufacturer/model string for realism
- A `/proc` or `/sys` entry exposing current state without needing `read()`
- A minimal ioctl to force-reset the state machine on demand, for repeatable demos

## 7. Deliverables

- `atmodem.c` + `Makefile`
- A small userspace test script (bash or C) that opens the device, issues each command in sequence, and prints responses — this doubles as your demo script
- README: build/load/unload steps, command reference with example input/output, and a short note on the state machine
- A `dmesg` excerpt (or short recording) showing load → command sequence → unload with zero errors, as demo evidence

## 8. Success Criteria

- Clean load/unload across at least 5 consecutive cycles, no kernel warnings or oopses
- All P0 commands return correct, state-appropriate responses when driven by the test script
- End-to-end demoable and explainable in under 3 minutes

## 9. Risks / Safety Notes

- Kernel-space bugs (bad pointers, missing bounds checks) can crash or hang the whole machine — this project is developed and tested directly on the dev machine rather than an isolated VM/Pi, so be ready for the occasional reboot and save work before every `insmod`/`rmmod` cycle.
- The `copy_to_user()` / `copy_from_user()` boundary between kernel and user space is the most common source of first-driver bugs — worth being as careful with as the AT-command logic itself.

## 10. Open Questions

- ~~VM or Raspberry Pi for development~~ — resolved: developed and tested directly on the Arch Linux dev machine.
- ~~Is the P1 ioctl reset worth adding~~ — resolved: implemented, along with the other two P1 items (identity strings, `/proc/atmodem`). See `README.md`'s Verified section for the confirmed end-to-end run.
