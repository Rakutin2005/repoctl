#!/usr/bin/env bash
# Generate test packages with `repoctl build` (no external packaging tools).
# Every package ships its own files so they can be installed together.
#   tests/e2e/mkpkgs.sh <build-dir> <out-dir>
set -eu
B=$1; O=$2
rm -rf "$O"; mkdir -p "$O"
cat > "$O/modules.conf" <<CONF
modules {
    rpm    $B/src/modules/rpm/librpm.so;
    deb    $B/src/modules/deb/libdeb.so;
    pacman $B/src/modules/pacman/libpacman.so;
    docker $B/src/modules/docker/libdocker.so;
}
CONF
stage() { # <name> -> staging dir with /usr/bin/<name> and /usr/share/<name>/data.txt
    local s="$O/stage-$1"
    mkdir -p "$s/usr/bin" "$s/usr/share/$1"
    printf '#!/bin/sh\necho "%s works"\n' "$1" > "$s/usr/bin/$1"; chmod 755 "$s/usr/bin/$1"
    echo "data of $1" > "$s/usr/share/$1/data.txt"
    echo "$s"
}
R="$B/src/repoctl/repoctl -c $O/modules.conf -q"
$R build deb    "$(stage libalpha)" -o "$O/libalpha_1.2-1_amd64.deb" --name libalpha --version 1.2-1 --arch amd64 --summary "alpha library" --provides "libalpha1 = 1.2"
$R build deb    "$(stage beta)" -o "$O/beta_2.0-1_amd64.deb" --name beta --version 2.0-1 --arch amd64 --summary "beta tool" --requires "libalpha >= 1.0" --requires "coreutils"
$R build deb    "$(stage gamma)" -o "$O/gamma_0.9_all.deb" --name gamma --version 0.9 --arch all --summary "gamma data" --requires "beta"
$R build pacman "$(stage hello)" -o "$O/hello-2.0-3-x86_64.pkg.tar.zst" --name hello --version 2.0-3 --arch x86_64 --summary hello --requires "hello-data"
$R build pacman "$(stage hello-data)" -o "$O/hello-data-1.0-1-any.pkg.tar.zst" --name hello-data --version 1.0-1 --arch any --summary "hello data"
$R build docker "$(stage a)" -o "$O/a.tar" --name a --version 1.0 --arch x86_64
$R build docker "$(stage b)" -o "$O/b.tar" --name b --version 2.0 --arch x86_64
$R build rpm    "$(stage demo)" -o "$O/demo-1.0-1.x86_64.rpm" --name demo --version 1.0-1 --arch x86_64 --summary demo --license MIT --requires "demo-lib"
$R build rpm    "$(stage demo-lib)" -o "$O/demo-lib-1.0-1.x86_64.rpm" --name demo-lib --version 1.0-1 --arch x86_64 --summary "demo library" --license MIT
rm -rf "$O"/stage-* "$O/modules.conf"
ls "$O"
