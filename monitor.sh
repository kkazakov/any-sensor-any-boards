#!/usr/bin/env bash
# Stream the sensor's serial log. Ctrl-C to stop.
#
# Usage:
#   ./monitor.sh                 # auto-detect the port, print output as it arrives
#   ./monitor.sh /dev/ttyUSB0    # explicit port
#   ./monitor.sh --reset         # reset the board first and show its boot log
#   ./monitor.sh --baud 115200   # override the baud rate (default 9600)
#
# Environment:
#   SERIAL_PORT  same as passing the port as an argument
set -euo pipefail
cd "$(dirname "$0")"

PORT="${SERIAL_PORT:-}"
BAUD=9600
RESET=0

while [ $# -gt 0 ]; do
    case "$1" in
        --reset) RESET=1 ;;
        --baud)
            shift
            BAUD="${1:?--baud needs a value}"
            ;;
        -h|--help)
            sed -n '2,11p' "$0"
            exit 0
            ;;
        /dev/*) PORT="$1" ;;
        *)
            echo "Unknown argument: $1" >&2
            exit 2
            ;;
    esac
    shift
done

if [ -z "$PORT" ]; then
    ports=$(ls /dev/ttyUSB* /dev/ttyACM* 2>/dev/null || true)
    if [ -z "$ports" ]; then
        echo "No serial port found (/dev/ttyUSB* or /dev/ttyACM*)" >&2
        exit 1
    fi
    if [ "$(echo "$ports" | wc -l)" -gt 1 ]; then
        echo "Multiple serial ports found, pass one explicitly:" >&2
        echo "$ports" >&2
        exit 1
    fi
    PORT="$ports"
fi

# pio device monitor needs a TTY on stdin, so drive the port directly. The
# heredoc executes as the process, so Ctrl-C reaches Python directly.
exec python3 - "$PORT" "$BAUD" "$RESET" <<'PY'
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial missing (it ships with PlatformIO): python3 -m pip install pyserial")

port, baud, reset = sys.argv[1], int(sys.argv[2]), sys.argv[3] == "1"

try:
    dev = serial.Serial(port, baud, timeout=1, exclusive=True)
except Exception as exc:
    sys.exit(f"Cannot open {port}: {exc}\nAnother monitor may be running (check: fuser {port}).")

if reset:
    dev.dtr = False
    dev.rts = True
    time.sleep(0.1)
    dev.rts = False

print(f"--- {port} @ {baud}, Ctrl-C to stop ---", file=sys.stderr, flush=True)

try:
    while True:
        chunk = dev.read(256)
        if chunk:
            # Boot-time noise is not UTF-8; write bytes straight through.
            sys.stdout.buffer.write(chunk)
            sys.stdout.flush()
except KeyboardInterrupt:
    pass
finally:
    try:
        dev.close()
    except Exception:
        pass
    print(file=sys.stderr, flush=True)
PY
