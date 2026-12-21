#!/data/user/0/ai.antigem/files/usr/bin/bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${TMPDIR:-${PREFIX:-/tmp}/tmp}"
BIN="$OUT_DIR/typing_maestro_hud"

if [[ "${1:-}" == "--shot" ]]; then
    mkdir -p "$OUT_DIR"
    make -C "$DIR" -j"$(nproc 2>/dev/null || echo 4)"
    exec env SDL_VIDEO_DRIVER="${SDL_VIDEO_DRIVER:-offscreen}" \
             SDL_RENDER_DRIVER="${SDL_RENDER_DRIVER:-software}" \
             "$BIN" "$@"
fi

if [[ "${1:-}" == "--vnc" ]]; then
    shift
    exec bash "$DIR/vnc.sh" "$@"
fi

if [[ "${1:-}" == "--x11" ]]; then
    shift
fi

mkdir -p "$OUT_DIR"
make -C "$DIR" -j"$(nproc 2>/dev/null || echo 4)"

export DISPLAY="${DISPLAY:-:0}"
DISP_NUM="${DISPLAY#:}"
DISP_NUM="${DISP_NUM%%.*}"
DISP_NUM="${DISP_NUM:-0}"
X_SOCK="$OUT_DIR/.X11-unix/X${DISP_NUM}"
X_LOCK="$OUT_DIR/.X${DISP_NUM}-lock"
TX11_LOG="$OUT_DIR/termux_x11_${DISP_NUM}.log"

x11_alive() {
    if [[ -f "$X_LOCK" ]]; then
        local pid
        pid="$(tr -dc '0-9' < "$X_LOCK" 2>/dev/null || true)"
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            return 0
        fi
    fi
    if pgrep -f "[t]ermux-x11.*:${DISP_NUM}(\$|[[:space:]])" >/dev/null 2>&1; then
        return 0
    fi
    if pgrep -f "[X]vnc.*:${DISP_NUM}(\$|[[:space:]])" >/dev/null 2>&1; then
        return 0
    fi
    return 1
}

if ! x11_alive; then
    rm -f "$X_SOCK" "$X_LOCK"
fi

if [[ ! -S "$X_SOCK" ]]; then
    TX_PID=""
    if ! x11_alive; then
        if ! command -v termux-x11 >/dev/null 2>&1; then
            echo "Error: termux-x11 not found in PATH ($PATH)." >&2
            exit 1
        fi
        export XKB_CONFIG_ROOT="${XKB_CONFIG_ROOT:-${PREFIX:-/data/user/0/ai.antigem/files/usr}/share/X11/xkb}"
        nohup env TMPDIR="$OUT_DIR" XKB_CONFIG_ROOT="$XKB_CONFIG_ROOT" termux-x11 "$DISPLAY" >"$TX11_LOG" 2>&1 &
        TX_PID=$!
        echo "Starting Termux:X11 on $DISPLAY (please wait, first start can take 5-10s)..."
    else
        echo "Waiting for Termux:X11 on $DISPLAY ..."
    fi
    for _ in $(seq 1 120); do
        if [[ -S "$X_SOCK" ]]; then
            break
        fi
        if [[ -n "$TX_PID" ]] && ! kill -0 "$TX_PID" 2>/dev/null; then
            echo "Termux:X11 exited early. Log:" >&2
            cat "$TX11_LOG" >&2 || true
            exit 1
        fi
        sleep 0.2
    done
    if [[ ! -S "$X_SOCK" ]]; then
        echo "Timed out waiting for Termux:X11 socket ($X_SOCK). Log:" >&2
        cat "$TX11_LOG" >&2 || true
        exit 1
    fi
fi

echo "Connected to $DISPLAY ($X_SOCK). Launching Typing Maestro HUD..."
if command -v am >/dev/null 2>&1; then
    am start --user 0 -n com.termux.x11/.MainActivity >/dev/null 2>&1 || true
fi
exec "$BIN" --fit "$@"
