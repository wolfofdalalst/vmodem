#!/usr/bin/env bash
#
# atmodem_test.sh - demo/test script for the atmodem virtual modem driver.
#
# Drives /dev/atmodem0 through the full P0 + P1 command set and prints
# each command/response pair, so this doubles as the demo recording.
# Requires the module already loaded (insmod atmodem.ko) and read/write
# access to /dev/atmodem0 (run as root or add a udev rule).

set -euo pipefail

DEV="${1:-/dev/atmodem0}"
PROC="/proc/atmodem"
REG_DELAY_S=3.5   # must exceed REG_DELAY_MS in atmodem.c
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RESET_BIN="$SCRIPT_DIR/atmodem_reset"

section() {
	printf '\n\033[1;36m== %s ==\033[0m\n' "$1"
}

# Sends one AT command and prints the response. Uses fd 3, opened once by
# the caller, so every send_cmd shares the same open() session/state.
send_cmd() {
	local cmd="$1" label="${2:-$1}" resp
	printf '  > %s\n' "$label"
	printf '%s\r\n' "$cmd" >&3
	resp="$(timeout 1 head -c 128 <&3 || true)"
	printf '  < %s\n' "$(printf '%s' "$resp" | tr -d '\r' | tr '\n' '|')"
}

show_proc() {
	if [[ -r "$PROC" ]]; then
		printf '  [%s] %s\n' "$PROC" "$(cat "$PROC")"
	fi
}

section "Opening $DEV"
exec 3<>"$DEV"

section "Liveness + pre-registration queries"
send_cmd "AT"
send_cmd "AT+CSQ" "AT+CSQ (still SEARCHING -> 99)"
show_proc

section "Unrecognized command"
send_cmd "AT+BOGUS"

section "Waiting ${REG_DELAY_S}s for the registration timer"
sleep "$REG_DELAY_S"
send_cmd "AT+CREG?" "AT+CREG? (now REGISTERED)"
show_proc

section "Signal quality once registered"
send_cmd "AT+CSQ" "AT+CSQ (REGISTERED -> pseudo-random 0-31)"

section "Identity commands"
send_cmd "ATI"
send_cmd "AT+CGMI"

section "Dial and hang up"
send_cmd "ATD5551234" "ATD5551234 (REGISTERED -> CONNECTED)"
show_proc
send_cmd "ATD5551234" "ATD5551234 while CONNECTED (-> ERROR)"
send_cmd "ATH" "ATH (CONNECTED -> REGISTERED)"
show_proc

section "ioctl reset"
# The device only allows one opener at a time (see README), so fd 3 must
# be closed before the reset helper can open it -- then reopened here to
# resume the fd-3-based send_cmd calls below.
exec 3<&- 3>&-
if [[ -x "$RESET_BIN" ]]; then
	"$RESET_BIN" "$DEV"
else
	echo "  (skipped: build test/atmodem_reset first -- see README)"
fi
exec 3<>"$DEV"
send_cmd "AT+CREG?" "AT+CREG? (back to SEARCHING after reset)"
show_proc

exec 3<&-
exec 3>&-

section "Done"
echo "All commands sent. Compare responses above against the README command reference."
