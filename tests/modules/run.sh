#!/usr/bin/env bash
# Run one module integration test with a standalone module build.
#   tests/modules/run.sh <rpm|deb|pacman|docker> <work-dir>
set -eu
FMT=$1; W=$2
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../src" && pwd)
mkdir -p "$W"
B="$W/build"
standalone() {
    cmake -S "$SRC/modules/$FMT" -B "$B" >/dev/null
    cmake --build "$B" -j"$(nproc)" 2>&1 | { grep -E "warning|error" || true; }
}
driver() { # <source> <output>
    gcc -std=c17 -Wall -Wextra -o "$2" "$1" \
        -I"$SRC/packlib/include" -I"$SRC/repolib/include" \
        -L"$B/packlib" -L"$B/repolib" -lrepolib -lpacklib \
        -Wl,-rpath,"$B/packlib:$B/repolib"
}
case "$FMT" in
    rpm)    exec "$HERE/rpm/run.sh" "$W/work" ;;
    deb)    standalone; exec "$HERE/deb/test.sh" "$B" "$W/work" ;;
    pacman) standalone; driver "$HERE/pacman/pacman_test.c" "$B/pacman_test"
            exec "$HERE/pacman/run.sh" "$B" "$W/work" ;;
    docker) standalone; driver "$HERE/docker/dk_test.c" "$B/dk_test"
            exec "$HERE/docker/run.sh" "$B" "$W/work" ;;
    *) echo "unknown module $FMT" >&2; exit 2 ;;
esac
