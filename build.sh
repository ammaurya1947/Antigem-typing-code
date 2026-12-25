#!/data/data/ai.antigem/files/usr/bin/bash
# Typing Maestro - manual Android build script
#
#   ./build.sh            incremental build: deps if missing -> libmain.so -> debug + release APK
#   ./build.sh all        same as above
#   ./build.sh deps       force rebuild OpenSSL + libcurl (static, arm64)
#   ./build.sh native     rebuild only libmain.so (native C++ app)
#   ./build.sh apk        rebuild only the APKs (uses existing libmain.so)
#   ./build.sh install    copy the release APK to /sdcard/Download and open the installer
#   ./build.sh status     show what is built, APK paths, sizes and log tails
#   ./build.sh clean      remove libmain.so / APK / Gradle build outputs (keeps third_party sources & libs)
#
# Logs are stored in ./logs/.  Third-party build scripts run inside the `adev`
# Ubuntu container when it is available (Termux), otherwise directly.

set -uo pipefail

ROOT="${TM_ANDROID_DIR:-}"
if [ -z "$ROOT" ]; then
    for cand in "$HOME/AndroidProjects/TypingMaestro" "$(cd "$(dirname "$0")/../AndroidProjects/TypingMaestro" 2>/dev/null && pwd)"; do
        if [ -n "$cand" ] && [ -f "$cand/gradlew" ]; then ROOT="$cand"; break; fi
    done
fi
if [ -z "$ROOT" ] || [ ! -f "$ROOT/gradlew" ]; then
    echo "ERROR: Android project (TypingMaestro) not found. Set TM_ANDROID_DIR=/path/to/TypingMaestro." >&2
    exit 1
fi
ROOT="$(cd "$ROOT" && pwd)"
TP="$ROOT/third_party"
LOG_DIR="$ROOT/logs"
DIST="$ROOT/dist"
NATIVE_LIB="$ROOT/build-native/libmain.so"
JNI_DIR="$ROOT/app/src/main/jniLibs/arm64-v8a"
DEBUG_APK="$ROOT/app/build/outputs/apk/debug/app-debug.apk"
RELEASE_APK="$ROOT/app/build/outputs/apk/release/app-release.apk"
VERSION="1.0"

mkdir -p "$LOG_DIR" "$DIST"

say() { printf '==> %s\n' "$*"; }

# Run one command either inside the adev Ubuntu container (Termux) or locally.
in_env() {
    local cmd="$1"
    if command -v adev >/dev/null 2>&1; then
        adev "cd '$ROOT' && $cmd"
    else
        (cd "$ROOT" && bash -c "$cmd")
    fi
}

# Run a named step, saving its full output to logs/<name>.log while showing live progress.
run_step() {
    local name="$1" cmd="$2" log="$LOG_DIR/$1.log" rc pid tick=0 last
    say "$name (log: logs/$1.log)"
    in_env "$cmd" >"$log" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        sleep 5
        tick=$((tick + 5))
        last="$(tail -n 1 "$log" 2>/dev/null | tr -d '\r' | cut -c1-90)"
        printf '\r    %3ds  %s\033[K' "$tick" "${last:-working...}"
    done
    wait "$pid"
    rc=$?
    printf '\r\033[K'
    if [ $rc -ne 0 ]; then
        echo "FAILED: $name (exit $rc). Last 30 lines of $log:"
        tail -30 "$log"
        exit $rc
    fi
    echo "    OK ($(awk -v t="$tick" 'BEGIN{printf "%dm%02ds", int(t/60), t%60}') — log: logs/$name.log)"
}

build_deps() {
    run_step "openssl" "bash '$TP/build_openssl.sh'"
    run_step "curl" "bash '$TP/build_curl.sh'"
}

ensure_deps() {
    if [ ! -f "$TP/android-arm64/lib/libssl.a" ] || [ ! -f "$TP/android-arm64/lib/libcrypto.a" ]; then
        run_step "openssl" "bash '$TP/build_openssl.sh'"
    fi
    if [ ! -f "$TP/android-arm64/lib/libcurl.a" ]; then
        run_step "curl" "bash '$TP/build_curl.sh'"
    fi
}

build_native() {
    ensure_deps
    run_step "native" "bash '$TP/build_native.sh'"
    if [ ! -f "$NATIVE_LIB" ]; then
        echo "ERROR: $NATIVE_LIB was not produced" >&2
        exit 1
    fi
    mkdir -p "$JNI_DIR"
    cp -f "$NATIVE_LIB" "$JNI_DIR/libmain.so"
    # Drop debug info so the APK stays small (build-native/libmain.so keeps it for debugging)
    if command -v llvm-strip >/dev/null 2>&1; then
        llvm-strip --strip-debug "$JNI_DIR/libmain.so"
    fi
    say "copied libmain.so ($(du -h "$JNI_DIR/libmain.so" | cut -f1)) -> app/src/main/jniLibs/arm64-v8a/"
}

build_apk() {
    if [ ! -f "$JNI_DIR/libmain.so" ]; then
        echo "ERROR: app/src/main/jniLibs/arm64-v8a/libmain.so missing. Run ./build.sh native first." >&2
        exit 1
    fi
    run_step "gradle" "./gradlew assembleDebug assembleRelease --console=plain"
    if [ ! -f "$DEBUG_APK" ] || [ ! -f "$RELEASE_APK" ]; then
        echo "ERROR: APK outputs missing" >&2
        exit 1
    fi
    cp -f "$DEBUG_APK" "$DIST/TypingMaestro-${VERSION}-debug.apk"
    cp -f "$RELEASE_APK" "$DIST/TypingMaestro-${VERSION}-release.apk"
    say "APK built:"
    echo "    $DIST/TypingMaestro-${VERSION}-debug.apk  ($(du -h "$DIST/TypingMaestro-${VERSION}-debug.apk" | cut -f1))"
    echo "    $DIST/TypingMaestro-${VERSION}-release.apk  ($(du -h "$DIST/TypingMaestro-${VERSION}-release.apk" | cut -f1))"
    echo "    $DEBUG_APK"
    echo "    $RELEASE_APK"
}

build_all() {
    ensure_deps
    build_native
    build_apk
}

show_status() {
    local f
    echo "Typing Maestro build status ($ROOT)"
    echo
    for f in \
        "$TP/android-arm64/lib/libssl.a" \
        "$TP/android-arm64/lib/libcrypto.a" \
        "$TP/android-arm64/lib/libcurl.a" \
        "$NATIVE_LIB" \
        "$JNI_DIR/libmain.so" \
        "$DIST/TypingMaestro-${VERSION}-debug.apk" \
        "$DIST/TypingMaestro-${VERSION}-release.apk"
    do
        if [ -f "$f" ]; then
            printf '  [x] %-62s %s\n' "${f#$ROOT/}" "$(du -h "$f" | cut -f1)"
        else
            printf '  [ ] %-62s missing\n' "${f#$ROOT/}"
        fi
    done
    echo
    if pgrep -f "$ROOT|ninja|gradlew|build_native|build_curl|build_openssl" >/dev/null 2>&1; then
        echo "A build process seems to be running right now:"
        pgrep -af 'ninja|clang|gradle|javac|build_native|build_curl|build_openssl' | grep -v pgrep | head -8
    else
        echo "No build running."
    fi
    echo
    echo "Log files:"
    local logs=("$LOG_DIR"/*.log)
    if [ -f "${logs[0]}" ]; then
        ls -lt "$LOG_DIR"/*.log | awk '{printf "  %s  %s %s  %s\n", $6, $7, $8, $9}'
    else
        echo "  (none yet)"
    fi
}

install_apk() {
    local apk="$DIST/TypingMaestro-${VERSION}-release.apk"
    [ -f "$apk" ] || { echo "ERROR: $apk not found. Run ./build.sh first." >&2; exit 1; }
    cp -f "$apk" /sdcard/Download/TypingMaestro.apk
    say "Copied to /sdcard/Download/TypingMaestro.apk"
    if command -v termux-open >/dev/null 2>&1; then
        termux-open /sdcard/Download/TypingMaestro.apk
    else
        echo "Open /sdcard/Download/TypingMaestro.apk in your file manager to install."
    fi
}

case "${1:-all}" in
    all)     build_all ;;
    deps)    build_deps ;;
    native)  build_native ;;
    apk)     build_apk ;;
    status)  show_status ;;
    install) install_apk ;;
    clean)
        rm -rf "$ROOT/build-native" "$ROOT/app/build" "$ROOT/app/.cxx" "$ROOT/dist" "$JNI_DIR/libmain.so"
        say "Cleaned native/Gradle outputs (third_party sources and libraries kept)"
        ;;
    -h|--help|help)
        sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
        ;;
    *)
        echo "Unknown command: $1" >&2
        sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
        exit 1
        ;;
esac
