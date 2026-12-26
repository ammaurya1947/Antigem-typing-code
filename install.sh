#!/data/user/0/ai.antigem/files/usr/bin/bash
# Typing Maestro - install the built APK on the device
#
#   ./install.sh              auto-rebuild if sources changed, then install release APK
#   ./install.sh --debug      same, but install debug APK
#   ./install.sh --no-build   install existing APK without rebuilding
#   ./install.sh /path/x.apk  install a specific APK (no rebuild)
#
# Copies the APK to /sdcard/Download/TypingMaestro.apk and opens the system installer.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="${TM_ANDROID_DIR:-}"
if [ -z "$ROOT" ]; then
    for cand in "$HOME/AndroidProjects/TypingMaestro" "$SCRIPT_DIR/../AndroidProjects/TypingMaestro"; do
        if [ -n "$cand" ] && [ -f "$cand/gradlew" ]; then ROOT="$cand"; break; fi
    done
fi
if [ -z "$ROOT" ] || [ ! -f "$ROOT/gradlew" ]; then
    echo "ERROR: Android project (TypingMaestro) not found. Set TM_ANDROID_DIR=/path/to/TypingMaestro." >&2
    exit 1
fi
ROOT="$(cd "$ROOT" && pwd)"

VARIANT="release"
AUTO_BUILD=1
EXPLICIT_APK=""
for arg in "$@"; do
    case "$arg" in
        --debug) VARIANT="debug" ;;
        --release) VARIANT="release" ;;
        --no-build) AUTO_BUILD=0 ;;
        -h|--help)
            sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *) EXPLICIT_APK="$arg" ;;
    esac
done
if [ -n "$EXPLICIT_APK" ]; then
    AUTO_BUILD=0
fi

find_apk() {
    if [ -n "$EXPLICIT_APK" ]; then
        printf '%s\n' "$EXPLICIT_APK"
    else
        ls -t "$ROOT"/dist/TypingMaestro-*-"$VARIANT".apk 2>/dev/null | head -1 || true
    fi
}

# True if any source/asset used to build the APK is newer than the APK.
needs_rebuild() {
    local apk="$1"
    [ -f "$apk" ] || return 0
    local newer
    newer="$(find "$SCRIPT_DIR" \
        \( -path "$SCRIPT_DIR/.git" -o -path "$SCRIPT_DIR/fonts" \) -prune -o \
        \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' -o -name '*.c' -o -name 'Makefile' \) \
        -newer "$apk" -print -quit 2>/dev/null)"
    [ -n "$newer" ] && return 0
    newer="$(find "$SCRIPT_DIR/fonts" -type f -newer "$apk" -print -quit 2>/dev/null || true)"
    [ -n "$newer" ] && return 0
    newer="$(find "$ROOT/app/src/main" -path "$ROOT/app/src/main/jniLibs" -prune -o \
        -type f -newer "$apk" -print -quit 2>/dev/null || true)"
    [ -n "$newer" ] && return 0
    for f in "$ROOT/app/build.gradle.kts" "$ROOT/build.gradle.kts" "$ROOT/gradle.properties" \
             "$ROOT/native/CMakeLists.txt" "$ROOT/third_party/build_native.sh"; do
        if [ -f "$f" ] && [ "$f" -nt "$apk" ]; then return 0; fi
    done
    return 1
}

APK="$(find_apk)"
if [ "$AUTO_BUILD" = "1" ] && needs_rebuild "$APK"; then
    echo "==> Sources changed or APK missing — rebuilding before install..."
    bash "$SCRIPT_DIR/build.sh" all
    APK="$(find_apk)"
fi

if [ -z "$APK" ] || [ ! -f "$APK" ]; then
    echo "ERROR: APK not found. Run ./build.sh apk first." >&2
    exit 1
fi

DEST="/sdcard/Download/TypingMaestro.apk"
mkdir -p /sdcard/Download
cp -f "$APK" "$DEST"
echo "==> Copied $(basename "$APK") ($(du -h "$APK" | cut -f1)) -> $DEST"

open_installer() {
    local apk="$1" out=""
    # AntiGem's built-in terminal: termux-open's broadcast is silently dropped,
    # but the exported TermuxOpenActivity hands the APK to the system installer
    # through AntiGem's FileProvider.
    if command -v pm >/dev/null 2>&1 &&
       pm list packages ai.antigem 2>/dev/null | grep -qx 'package:ai.antigem'; then
        out="$(am start -n ai.antigem/.app.TermuxOpenActivity \
            -a android.intent.action.VIEW -d "$apk" 2>&1 || true)"
        if printf '%s\n' "$out" | grep -q '^Starting:'; then
            return 0
        fi
    fi
    if command -v termux-open >/dev/null 2>&1; then
        termux-open --content-type application/vnd.android.package-archive "$apk" >/dev/null 2>&1 || true
        return 0
    fi
    return 1
}

if open_installer "$DEST"; then
    echo "==> Installer opened — tap Install / Update on your phone."
else
    echo "==> Open $DEST in Files to install."
fi
