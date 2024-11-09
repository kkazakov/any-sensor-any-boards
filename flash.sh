#!/usr/bin/env bash
# Flash firmware, then stream the device's serial log.
#
# Usage:
#   ./flash.sh --env d1_mini
#   ./flash.sh --env d1_mini /dev/ttyUSB1
#   ./flash.sh --env d1_mini --no-monitor
#   ./flash.sh --env d1_mini --build-only
#
# Environment:
#   SERIAL_PORT  same as passing the port as an argument
set -euo pipefail
cd "$(dirname "$0")"

PORT="${SERIAL_PORT:-}"
ENV=""
MONITOR=1
BUILD_ONLY=0

# Board list parsed from platformio.ini: name<TAB>board<TAB>BOARD_NAME.
board_list() {
    awk '
        /^\[env:/ {
            if (name != "") print name "\t" board "\t" label
            name = $0
            sub(/^\[env:/, "", name)
            sub(/\]$/, "", name)
            board = ""; label = ""
            next
        }
        /^board[ \t]*=/ {
            board = $0
            sub(/^board[ \t]*=[ \t]*/, "", board)
            next
        }
        /BOARD_NAME=/ {
            line = $0
            gsub(/\047/, "", line)
            if (match(line, /BOARD_NAME="[^"]*"/)) {
                label = substr(line, RSTART + 11, RLENGTH - 11)
                gsub(/"/, "", label)
            }
            next
        }
        /^\[/ && name != "" {
            print name "\t" board "\t" label
            name = ""
        }
        END { if (name != "") print name "\t" board "\t" label }
    ' platformio.ini
}

print_boards() {
    echo "Supported boards:"
    board_list | while IFS=$'\t' read -r name board label; do
        printf "  %-14s %-14s %s\n" "$name" "$board" "$label"
    done
}

board_exists() {
    board_list | awk -F'\t' -v want="$1" '$1 == want { found = 1 } END { exit !found }'
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --no-monitor) MONITOR=0 ;;
        --build-only) BUILD_ONLY=1 ;;
        --env|-e)
            if [ "$#" -lt 2 ]; then
                echo "Error: --env needs a board name." >&2
                echo >&2
                print_boards >&2
                exit 2
            fi
            ENV="$2"
            shift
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

if [ -z "$ENV" ]; then
    echo "Error: no board selected." >&2
    echo >&2
    print_boards >&2
    echo >&2
    echo "Pass one with --env, e.g.: ./flash.sh --env d1_mini" >&2
    exit 2
fi

if ! board_exists "$ENV"; then
    echo "Error: unknown board '$ENV'." >&2
    echo >&2
    print_boards >&2
    exit 2
fi

find_port() {
    local ports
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
    echo "$ports"
}

if [ "$BUILD_ONLY" -eq 1 ]; then
    exec pio run -e "$ENV"
fi

if [ -z "$PORT" ]; then
    PORT="$(find_port)"
fi
echo "Environment: $ENV"
echo "Port: $PORT"

# A running monitor keeps the port open; esptool's error for that is unhelpful.
if fuser -s "$PORT" 2>/dev/null; then
    holders=$(fuser "$PORT" 2>/dev/null | tr -s ' ')
    echo "Port $PORT is busy (held by:$holders)." >&2
    echo "Stop it first, e.g.: pkill -f 'python3 - $PORT'" >&2
    exit 1
fi

# grep -a is required: ESP boot noise at 9600 baud is not UTF-8 and plain grep
# discards the whole stream. set +e keeps a non-matching grep from hiding the
# real upload status.
set +e
pio run -e "$ENV" -t upload --upload-port "$PORT" 2>&1 | grep -aE 'error|Error|FAILED|SUCCESS|Hash|Wrote|RAM:|Flash:'
status=${PIPESTATUS[0]}
set -e

if [ "$status" -ne 0 ]; then
    echo "Upload failed (exit $status)" >&2
    exit "$status"
fi

if [ "$MONITOR" -eq 0 ]; then
    exit 0
fi

# Native-USB boards (ESP32-S2/S3) can re-enumerate to a different ttyACM port.
if [ ! -e "$PORT" ]; then
    PORT="$(find_port)"
fi

# Hand the port over to the monitor; --reset shows the startup log.
exec "$(dirname "$0")/monitor.sh" "$PORT" --reset
