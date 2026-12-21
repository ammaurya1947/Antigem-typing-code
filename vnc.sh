#!/data/user/0/ai.antigem/files/usr/bin/bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${TMPDIR:-${PREFIX:-/tmp}/tmp}"
BIN="$OUT_DIR/typing_maestro_hud"
VNC_DISP="${VNC_DISP:-:1}"
VNC_PORT="${VNC_PORT:-5901}"

# Pick a landscape VNC resolution with the same aspect ratio as the device
# screen (the HUD is a 3-column landscape dashboard). VNC_RES can still be set
# explicitly (WxH) to override auto-detection; VNC clients that support remote
# resizing (e.g. AVNC's "Resize remote session to local window") can resize the
# Xvnc desktop at runtime and the HUD follows the new framebuffer size.
detect_vnc_res() {
    local explicit="${VNC_RES:-auto}"
    if [[ "$explicit" != "auto" ]]; then
        local ew eh
        if [[ "$explicit" =~ ^([0-9]+)x([0-9]+)$ ]]; then
            ew="${BASH_REMATCH[1]}"; eh="${BASH_REMATCH[2]}"
            if (( ew >= 200 && eh >= 200 && ew <= 10000 && eh <= 10000 )); then
                printf '%s\n' "$explicit"
                return 0
            fi
        fi
        echo "Warning: invalid VNC_RES='$explicit' (expected WxH or auto); auto-detecting screen size." >&2
    fi

    local w="" h=""

    # 1) Android DisplayManager.getStableDisplaySize() via binder.
    #    Requires no permissions. Transaction code is 25 on Android 11-13 and
    #    26 on Android 14+; reply parcel is: exception(0), present(1), width, height.
    if command -v service >/dev/null 2>&1; then
        local sdk codes code out cleaned tw th words=()
        sdk="$(getprop ro.build.version.sdk 2>/dev/null || echo 0)"
        if [[ "$sdk" =~ ^[0-9]+$ ]] && (( sdk >= 34 )); then
            codes=(26 25)
        else
            codes=(25 26)
        fi
        for code in "${codes[@]}"; do
            out="$(timeout 3 service call display "$code" 2>/dev/null || true)"
            [[ "$out" == *"Parcel("* ]] || continue
            cleaned="$(printf '%s\n' "$out" | sed -n 's/.*Parcel(\([0-9a-fA-F ]*\).*/\1/p' | head -n1)"
            words=()
            read -r -a words <<< "$cleaned" || true
            if (( ${#words[@]} >= 4 )) && [[ "${words[0]}" == "00000000" && "${words[1]}" == "00000001" ]]; then
                tw=$((16#${words[2]})); th=$((16#${words[3]}))
                if (( tw >= 200 && th >= 200 && tw <= 10000 && th <= 10000 )); then
                    w="$tw"; h="$th"
                    break
                fi
            fi
        done
    fi

    # 2) Standard Android wm size (prefer active override size over physical size).
    if [[ -z "$w" ]] && command -v wm >/dev/null 2>&1; then
        local out=""
        out="$(timeout 3 wm size 2>/dev/null || true)"
        local over_re='Override size: ([0-9]+)x([0-9]+)'
        local phys_re='Physical size: ([0-9]+)x([0-9]+)'
        if [[ "$out" =~ $over_re ]]; then
            w="${BASH_REMATCH[1]}"; h="${BASH_REMATCH[2]}"
        elif [[ "$out" =~ $phys_re ]]; then
            w="${BASH_REMATCH[1]}"; h="${BASH_REMATCH[2]}"
        fi
    fi

    # 3) dumpsys window/display fallbacks.
    if [[ -z "$w" ]] && command -v dumpsys >/dev/null 2>&1; then
        local out=""
        out="$(timeout 4 dumpsys window displays 2>/dev/null || true)"
        local cur_re='cur=([0-9]+)x([0-9]+)'
        local init_re='init=([0-9]+)x([0-9]+)'
        local real_re='real ([0-9]+) x ([0-9]+)'
        if [[ "$out" =~ $cur_re || "$out" =~ $init_re ]]; then
            w="${BASH_REMATCH[1]}"; h="${BASH_REMATCH[2]}"
        else
            out="$(timeout 4 dumpsys display 2>/dev/null || true)"
            if [[ "$out" =~ $real_re ]]; then
                w="${BASH_REMATCH[1]}"; h="${BASH_REMATCH[2]}"
            fi
        fi
    fi

    # 4) Framebuffer virtual size.
    if [[ -z "$w" && -r /sys/class/graphics/fb0/virtual_size ]]; then
        local fb=""
        fb="$(cat /sys/class/graphics/fb0/virtual_size 2>/dev/null || true)"
        if [[ "$fb" =~ ^([0-9]+),([0-9]+)$ ]]; then
            w="${BASH_REMATCH[1]}"; h="${BASH_REMATCH[2]}"
        fi
    fi

    if [[ -z "$w" || -z "$h" ]]; then
        echo "Warning: could not detect screen size; falling back to 1280x720." >&2
        printf '1280x720\n'
        return 0
    fi

    # The HUD layout is landscape; use the screen's long side as width so the
    # desktop is not a cramped portrait strip on a landscape VNC viewer.
    if (( h > w )); then
        local tmp="$w"; w="$h"; h="$tmp"
    fi

    # Keep the exact screen aspect ratio, but cap very large displays so the
    # software-rendered VNC session stays responsive. Set VNC_MAX_DIM=0 to keep
    # the native screen resolution.
    local max_dim="${VNC_MAX_DIM:-1600}"
    if [[ "$max_dim" =~ ^[0-9]+$ ]] && (( max_dim > 0 )); then
        local long="$w"
        (( h > long )) && long="$h"
        if (( long > max_dim )); then
            w=$(( (w * max_dim + long / 2) / long ))
            h=$(( (h * max_dim + long / 2) / long ))
            (( w >= 2 )) || w=2
            (( h >= 2 )) || h=2
        fi
    fi

    printf '%sx%s\n' "$w" "$h"
}

VNC_RES="$(detect_vnc_res)"

DISP_NUM="${VNC_DISP#:}"
DISP_NUM="${DISP_NUM%%.*}"
DISP_NUM="${DISP_NUM:-1}"
X_SOCK="$OUT_DIR/.X11-unix/X${DISP_NUM}"
X_LOCK="$OUT_DIR/.X${DISP_NUM}-lock"
XVNC_LOG="$OUT_DIR/xvnc_${DISP_NUM}.log"
HUD_LOG="$OUT_DIR/hud_vnc_${DISP_NUM}.log"

stop_vnc() {
    if [[ -f "$X_LOCK" ]]; then
        local pid
        pid="$(tr -dc '0-9' < "$X_LOCK" 2>/dev/null || true)"
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill "$pid" 2>/dev/null || true
        fi
    fi
    pkill -f "[X]vnc ${VNC_DISP}(\$|[[:space:]])" 2>/dev/null || true
    pkill -f "[t]yping_maestro_hud" 2>/dev/null || true
    rm -f "$X_SOCK" "$X_LOCK"
}

if [[ "${1:-}" == "stop" ]] || [[ "${1:-}" == "--stop" ]]; then
    stop_vnc
    echo "Stopped VNC server on $VNC_DISP (port $VNC_PORT)."
    exit 0
fi

BG_MODE=0
if [[ "${1:-}" == "--bg" ]]; then
    BG_MODE=1
    shift
fi

mkdir -p "$OUT_DIR"
make -C "$DIR" -j"$(nproc 2>/dev/null || echo 4)"

xvnc_alive() {
    if [[ -f "$X_LOCK" ]]; then
        local pid
        pid="$(tr -dc '0-9' < "$X_LOCK" 2>/dev/null || true)"
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            return 0
        fi
    fi
    if pgrep -f "[X]vnc ${VNC_DISP}(\$|[[:space:]])" >/dev/null 2>&1; then
        return 0
    fi
    return 1
}

port_listening() {
    python3 -c "
import socket, sys
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.settimeout(0.25)
rc = s.connect_ex(('127.0.0.1', int(sys.argv[1])))
s.close()
sys.exit(0 if rc == 0 else 1)
" "$VNC_PORT" >/dev/null 2>&1
}

# Clean dead socket/lock left behind by a previous session
if ! xvnc_alive; then
    rm -f "$X_SOCK" "$X_LOCK"
fi

XVNC_PID=""
cleanup() {
    if [[ "$BG_MODE" -eq 0 ]] && [[ -n "$XVNC_PID" ]] && kill -0 "$XVNC_PID" 2>/dev/null; then
        kill "$XVNC_PID" 2>/dev/null || true
    fi
}
if [[ "$BG_MODE" -eq 0 ]]; then
    trap cleanup EXIT INT TERM
fi

if [[ ! -S "$X_SOCK" ]] || ! port_listening; then
    if ! command -v Xvnc >/dev/null 2>&1; then
        echo "Error: Xvnc not found. Install tigervnc first." >&2
        exit 1
    fi
    stop_vnc >/dev/null 2>&1 || true
    nohup env TMPDIR="$OUT_DIR" Xvnc "$VNC_DISP" \
        -geometry "$VNC_RES" -depth 24 \
        -rfbport "$VNC_PORT" -localhost no -SecurityTypes None \
        >"$XVNC_LOG" 2>&1 &
    XVNC_PID=$!
    for _ in $(seq 1 50); do
        if [[ -S "$X_SOCK" ]] && port_listening; then
            break
        fi
        if ! kill -0 "$XVNC_PID" 2>/dev/null; then
            echo "Xvnc failed to start on $VNC_DISP (port $VNC_PORT). Log:" >&2
            cat "$XVNC_LOG" >&2 || true
            exit 1
        fi
        sleep 0.15
    done
fi

if [[ ! -S "$X_SOCK" ]] || ! port_listening; then
    echo "Failed to start VNC server on $VNC_DISP (port $VNC_PORT). Log:" >&2
    cat "$XVNC_LOG" >&2 || true
    exit 1
fi

echo "========================================"
echo " VNC Server listening ($VNC_RES) on port $VNC_PORT"
echo " Connect from VNC / AVNC using:"
ip -4 -o addr show 2>/dev/null | awk '!/127\.0\.0\.1/ && !/ccmni/ {sub(/\/.*/,"",$4); printf "   %s:%s  (%s)\n", $4, "'"$VNC_PORT"'", $2}' || true
echo "   127.0.0.1:${VNC_PORT}  (local on same phone)"
echo " Tip: AVNC > profile > Advanced > enable 'Resize remote session to local window' for an exact fit."
echo " To stop later: ./vnc.sh stop"
echo "========================================"

VNC_ENV=(
    "TMPDIR=$OUT_DIR"
    "DISPLAY=$VNC_DISP"
    "TM_VNC=1"
    "SDL_VIDEO_DRIVER=x11"
    "SDL_RENDER_DRIVER=${SDL_RENDER_DRIVER:-software}"
    "SDL_MOUSE_FOCUS_CLICKTHROUGH=1"
)

if [[ "$BG_MODE" -eq 1 ]]; then
    pkill -f "[t]yping_maestro_hud" 2>/dev/null || true
    nohup env "${VNC_ENV[@]}" "$BIN" --fit "$@" >"$HUD_LOG" 2>&1 &
    echo "Started Typing Maestro HUD in background (PID $!)."
else
    env "${VNC_ENV[@]}" "$BIN" --fit "$@"
fi
