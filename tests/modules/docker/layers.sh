#!/bin/sh
# Layer storage of the docker module: import (split into deduplicated blobs),
# index from the rendered v2/ tree, incremental sync, GC, docker pull.
#
# Usage: layers.sh <build-dir> <workdir> <tag-prefix> <base-image>
#   expects <workdir>/{a,b,base}.tar from run.sh (docker save output)
set -eu
B=$1; W=$2; TAG=$3; BASE=$4
HERE=$(cd "$(dirname "$0")" && pwd)
MOD=$B/libdocker.so
T=$B/dk_test
PORT=${DK_TEST_PORT2:-$((20000 + ($$ + 7) % 20000))}
REG=127.0.0.1:$PORT
R=$W/layers
ok() { echo "ok: $*"; }
die() { echo "FAIL: $*" >&2; exit 1; }
blobs() { find "$R/blobs/sha256" -type f | wc -l; }
# unique digests referenced by every manifest in the pool (enabled + disabled)
refs() { find "$R/pool" -name manifest.json -exec grep -oh 'sha256:[a-f0-9]\{64\}' {} + | sort -u | wc -l; }
field() { sed -n "s/.*$1=\([0-9]*\).*/\1/p"; }

rm -rf "$R"; mkdir -p "$R"
BNAME=${BASE%%:*}; BTAG=${BASE#*:}

# --- import ------------------------------------------------------------
for i in base a b; do cp "$W/$i.tar" "$W/up-$i.tar"; done
"$T" "$MOD" import "$R" "$W/up-base.tar" | grep -q "pool/$BNAME/$BTAG/manifest.json" || die "import base"
"$T" "$MOD" import "$R" "$W/up-a.tar" | grep -q "pool/$TAG/a/1.0/manifest.json" || die "import a"
"$T" "$MOD" import "$R" "$W/up-b.tar" | grep -q "pool/$TAG/b/2.0/manifest.json" || die "import b"
for i in base a b; do [ ! -e "$W/up-$i.tar" ] || die "upload $i.tar kept"; done
[ -z "$(find "$R/pool" -name '*.tar')" ] || die "image.tar stored"
[ "$(blobs)" -eq "$(refs)" ] || die "blobs $(blobs) != referenced $(refs)"
# the base layer is referenced by all three manifests but stored once
# config digest comes first, then the layers: the base image's first layer
base_layer=$(grep -o 'sha256:[a-f0-9]\{64\}' "$R/pool/$BNAME/$BTAG/manifest.json" | sed -n 2p)
[ -n "$base_layer" ] || die "base layer digest"
n=$(grep -l "$base_layer" "$R"/pool/*/manifest.json "$R"/pool/*/*/manifest.json "$R"/pool/*/*/*/manifest.json 2>/dev/null | wc -l || true)
[ "$n" -eq 3 ] || die "base layer referenced by $n manifests"
[ "$(find "$R/blobs" -name "${base_layer#sha256:}" | wc -l)" -eq 1 ] || die "base layer not deduplicated"
ok "3 images imported: $(blobs) blobs, base layer stored once"
cp "$W/a.tar" "$W/up-a.tar"
"$T" "$MOD" import "$R" "$W/up-a.tar" >/dev/null 2>&1 && die "re-import without force accepted"
"$T" "$MOD" import "$R" "$W/up-a.tar" force | grep -q imported || die "forced re-import"
[ "$(blobs)" -eq "$(refs)" ] || die "forced re-import duplicated blobs"
ok "conflict without force, dedupe on forced re-import"

# --- stored package ----------------------------------------------------
"$T" "$MOD" inspect "$R/pool/$TAG/a/1.0/manifest.json" > "$W/sa.txt"
grep -qx "name=$TAG/a" "$W/sa.txt" || die "stored name"
grep -qx "tag=1.0" "$W/sa.txt" || die "stored tag"
grep -qx "summary=test image a" "$W/sa.txt" || die "stored labels"
grep -qx "attr.docker.storage=layers" "$W/sa.txt" || die "storage attr"
grep -q "^rel.requires=$BNAME = " "$W/sa.txt" || die "stored relation"
grep -q "^attr.docker.manifest.digest=$(grep '^attr.docker.manifest.digest=' "$W/a.txt" | cut -d= -f2)$" "$W/sa.txt" \
    || die "manifest digest changed by import"
ok "stored manifest parses like the archive (same digest)"

# --- render + index + incremental sync ---------------------------------
ln -s 2.0 "$R/pool/$TAG/b/stable"
"$T" "$MOD" sync "$R" > "$W/s1.txt"; cat "$W/s1.txt"
[ "$(field parsed < "$W/s1.txt")" -eq 3 ] || die "first sync must parse 3"
for f in "$R"/v2/*/blobs/sha256:* "$R"/v2/*/*/blobs/sha256:*; do
    [ -e "$f" ] || continue
    [ -L "$f" ] || die "blob $f is not a symlink"
    [ "sha256:$(sha256sum "$f" | cut -d' ' -f1)" = "$(basename "$f")" ] || die "blob link $f"
done
ok "v2 blobs are relative symlinks into blobs/sha256 (digests verified)"
grep -q '"stable"' "$R/v2/$TAG/b/tags/list" || die "alias tag"
"$T" "$MOD" index "$R" > "$W/idx.txt"; cat "$W/idx.txt"
[ "$(wc -l < "$W/idx.txt")" -eq 3 ] || die "index count"
grep -q "^$TAG/b .* pool/$TAG/b/2.0/manifest.json size=[0-9]* alias=stable$" "$W/idx.txt" || die "index b"
"$T" "$MOD" sync "$R" > "$W/s2.txt"; cat "$W/s2.txt"
grep -q "indexed=3 parsed=0 stale=0 changed=0 written=0" "$W/s2.txt" || die "unchanged repo re-rendered"
ok "index rebuilt from v2/: nothing parsed, nothing written"

# --- serve + pull --------------------------------------------------------
mkdir -p "$W/nginx2/logs" "$W/nginx2/tmp"
sed -e "/listen 80;/c\\    listen 127.0.0.1:$PORT;" -e "s|root /var/lib/repoctl/docker/images;|root $R;|" \
    -e "/server_name/d" "$HERE/nginx-registry.conf.example" > "$W/nginx2/server.conf"
cat > "$W/nginx2/nginx.conf" <<NGX
worker_processes 1;
pid $W/nginx2/nginx.pid;
error_log $W/nginx2/logs/error.log;
events { worker_connections 64; }
http {
    access_log $W/nginx2/logs/access.log;
    client_body_temp_path $W/nginx2/tmp/body;
    proxy_temp_path $W/nginx2/tmp/proxy;
    fastcgi_temp_path $W/nginx2/tmp/fcgi;
    uwsgi_temp_path $W/nginx2/tmp/uwsgi;
    scgi_temp_path $W/nginx2/tmp/scgi;
    include $W/nginx2/server.conf;
}
NGX
/usr/sbin/nginx -p "$W/nginx2" -c "$W/nginx2/nginx.conf"
cleanup2() {
    kill "$(cat "$W/nginx2/nginx.pid" 2>/dev/null)" 2>/dev/null || true
    docker rmi -f "$REG/$TAG/a:1.0" "$REG/$TAG/b:stable" "$REG/$BNAME:$BTAG" "$TAG/a:1.0" \
        >/dev/null 2>&1 || true
}
trap cleanup2 EXIT
sleep 0.5
docker pull -q "$REG/$TAG/a:1.0" >/dev/null || die "pull a from layer store"
[ "$(docker run --rm "$REG/$TAG/a:1.0")" = "hello from image a" ] || die "run a"
docker pull -q "$REG/$TAG/b:stable" >/dev/null || die "pull b:stable"
[ "$(docker run --rm "$REG/$TAG/b:stable")" = "hello from image b" ] || die "run b"
docker pull -q "$REG/$BNAME:$BTAG" >/dev/null || die "pull base"
ok "docker pull/run of layer-stored images through nginx"

# --- export (fflush) of a stored image ----------------------------------
docker rmi -f "$TAG/a:1.0" >/dev/null 2>&1 || true
"$T" "$MOD" export "$R/pool/$TAG/a/1.0/manifest.json" "$W/exported.tar" >/dev/null || die "export"
docker load -i "$W/exported.tar" >/dev/null || die "docker load of export"
[ "$(docker run --rm "$TAG/a:1.0")" = "hello from image a" ] || die "run exported"
ok "stored image exported as a loadable archive"

# --- disable + delete: GC ------------------------------------------------
before=$(blobs)
mv "$R/pool/$TAG/a/1.0" "$R/pool/$TAG/a/1.0.disabled"
"$T" "$MOD" sync "$R" > "$W/s3.txt"; cat "$W/s3.txt"
[ ! -e "$R/v2/$TAG/a" ] || die "disabled image still published"
[ "$(blobs)" -eq "$before" ] || die "disabled image lost blobs ($(blobs) != $before)"
ok "disabled image unpublished, its blobs kept"
b_only=$(grep -oh 'sha256:[a-f0-9]\{64\}' "$R/pool/$TAG/b/2.0/manifest.json" | sort -u)
rm -rf "$R/pool/$TAG/b"
"$T" "$MOD" sync "$R" > "$W/s4.txt"; cat "$W/s4.txt"
grep -q "stale=[1-9]" "$W/s4.txt" || die "deleted image not detected as stale"
[ "$(blobs)" -eq "$(refs)" ] || die "GC: blobs $(blobs) != referenced $(refs)"
[ -e "$R/blobs/sha256/${base_layer#sha256:}" ] || die "GC removed the shared base layer"
gone=0
for d in $b_only; do
    if grep -q "$d" "$R/pool/$BNAME/$BTAG/manifest.json" "$R/pool/$TAG/a/1.0.disabled/manifest.json"; then
        [ -e "$R/blobs/sha256/${d#sha256:}" ] || die "shared blob $d removed"
    else
        [ ! -e "$R/blobs/sha256/${d#sha256:}" ] || die "unique blob $d of deleted image kept"
        gone=$((gone + 1))
    fi
done
[ "$gone" -ge 2 ] || die "expected unique blobs of b to go ($gone)"
[ -z "$(find "$R" -name '*.rndr-progress')" ] || die "progress files left"
ok "deleted image: $gone unique blobs collected, shared blobs kept"
echo "DOCKER LAYER STORAGE TESTS PASSED"
