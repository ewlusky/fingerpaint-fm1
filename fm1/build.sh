#!/bin/sh
# SPDX-License-Identifier: MIT
# FINGERPAINT, FM-1 edition: fm1/app built with fm1-base (github.com/charlesvestal/fm1-base, MPL-2.0) at a pinned
# commit, with the felucca-bsp commit that fm1-base itself pins.
#   fm1/build.sh check       the sound engine and the player on the bench (fm1/test): a C compiler and Python 3
#                            with numpy; no fm1-base. It plays scripts through them and listens to what came out
#   fm1/build.sh prepare     fetch fm1-base and felucca-bsp into fm1/work/fm1-base (once)
#   fm1/build.sh host        prepare, then the app in fm1-base's host simulator: a C compiler and Python 3 with
#                            Pillow; no FM-1, no toolchain. It runs fm1/app/tests/*.txt: the log, the screenshots
#                            and the recordings are in fm1/out/host
#   fm1/build.sh [package]   prepare, then the FM-1 package: fm1/out/fingerpaint-fm1-<version>.fwsc. It needs
#                            JieLi's toolchain (Linux x86-64): fm1-base's tools/setup_toolchain.sh fetches it, pinned
#                            by hash; .github/workflows/fm1-build.yml does all of it on GitHub
# FINGERPAINT_FM1_VERSION sets the release's version (X.Y). A release needs fm1/docs/screen.png (the hubs' card);
# without it the build is a development build ("DEV" on the SETUP page, identity FM-1_95300).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
PIN=0a31f39f6cf4d263e34debda6ebf03375c799ffb
BSP_PIN=7a9d4da25e966b7635b6282f6da87025a4568e7e
VERSION="${FINGERPAINT_FM1_VERSION:-1.3}"
B="${FM1_BASE_DIR:-$HERE/work/fm1-base}"
MODE="${1:-package}"

fetch_pin() {    # DIR URL COMMIT: that commit alone, checked
    if [ ! -e "$1/.git" ]; then
        mkdir -p "$1"
        git -C "$1" init -q
        git -C "$1" fetch -q --depth 1 "$2" "$3"
        git -C "$1" checkout -q FETCH_HEAD
    fi
    [ "$(git -C "$1" rev-parse HEAD)" = "$3" ] || { echo "fm1/build.sh: $1 is not at $3" >&2; exit 1; }
}

prepare() {
    fetch_pin "$B" https://github.com/charlesvestal/fm1-base "$PIN"
    fetch_pin "$B/bsp" https://github.com/hugelton/felucca-bsp "$BSP_PIN"
    echo "fm1/build.sh: fm1-base $PIN with felucca-bsp $BSP_PIN in $B"
}

py() {           # fm1-base's own Python (its .venv, from tools/setup_toolchain.sh) when it is there
    if [ -x "$B/.venv/bin/python" ]; then echo "$B/.venv/bin/python"; else echo "${PYTHON:-python3}"; fi
}

case "$MODE" in
check)
    "${PYTHON:-python3}" "$HERE/test/check.py" ;;
prepare)
    prepare ;;
host)
    prepare
    (cd "$HERE" && "$(py)" "$B/tools/build.py" app --host)
    OUT="$HERE/out/host"
    rm -rf "$OUT"
    mkdir -p "$OUT"
    for t in "$HERE"/app/tests/*.txt; do
        n=$(basename "$t" .txt)
        mkdir -p "$OUT/$n"
        echo "== $n" | tee -a "$OUT/host.log"
        "$HERE/app/build/host/fingerpaint_host" "$t" "$OUT/$n" 2>&1 | tee -a "$OUT/host.log" || true
    done
    "$(py)" "$HERE/tools/wavstat.py" "$OUT"/*/*.wav | tee -a "$OUT/host.log"
    n=$(grep -c '^host: ' "$OUT/host.log" || true)
    want=$(ls "$HERE"/app/tests/*.txt | wc -l)
    if grep -q '^FAIL' "$OUT/host.log" || [ "$n" != "$want" ]; then
        echo "fm1/build.sh: the host simulator's checks failed ($n of $want scripts ran to their end):" >&2
        grep '^FAIL' "$OUT/host.log" >&2 || true
        exit 1
    fi
    echo "fm1/build.sh: $want scripts, every check passed" ;;
package)
    prepare
    rm -f "$HERE"/app/build/*.fwsc
    mkdir -p "$HERE/out"
    if [ -f "$HERE/docs/screen.png" ]; then
        (cd "$HERE" && "$(py)" "$B/tools/build.py" app --release "$VERSION")
        cp "$HERE/app/build/fingerpaint-$VERSION.fwsc" "$HERE/out/fingerpaint-fm1-$VERSION.fwsc"
    else
        (cd "$HERE" && "$(py)" "$B/tools/build.py" app)
        cp "$HERE/app/build/fingerpaint.fwsc" "$HERE/out/fingerpaint-fm1-dev.fwsc"
    fi
    ls -l "$HERE"/out/*.fwsc
    sha256sum "$HERE"/out/*.fwsc 2>/dev/null || shasum -a 256 "$HERE"/out/*.fwsc ;;
*)
    echo "usage: fm1/build.sh [check|prepare|host|package]" >&2; exit 2 ;;
esac
