#!/bin/sh
# End-to-end test of the docker module:
#   build two tiny images sharing a base layer (no network: base image must
#   be present locally), docker save them, load them through packlib/repolib,
#   render a static registry tree, serve it with nginx and docker pull/run.
#
# Usage: run.sh <build-dir-with-libdocker.so-and-dk_test> [workdir]
set -eu
B=${1:?build dir}
W=${2:-$(mktemp -d)}
HERE=$(cd "$(dirname "$0")" && pwd)
BASE=${DK_TEST_BASE:-busybox:1.36.1-musl}
PORT=${DK_TEST_PORT:-$((20000 + $$ % 20000))}
MOD=$B/libdocker.so
T=$B/dk_test
REG=127.0.0.1:$PORT
ok() { echo "ok: $*"; }
die() { echo "FAIL: $*" >&2; exit 1; }

docker image inspect "$BASE" >/dev/null 2>&1 || die "base image $BASE not present locally"
mkdir -p "$W/ctx-a" "$W/ctx-b" "$W/repo/pool"
REPO=$W/repo
TAG=rctest$$

# --- images -----------------------------------------------------------
echo "hello from image a" > "$W/ctx-a/a.txt"
printf 'FROM %s\nLABEL org.opencontainers.image.title="test image a" org.opencontainers.image.base.name="docker.io/library/%s"\nCOPY a.txt /a.txt\nCMD ["cat","/a.txt"]\n' "$BASE" "$BASE" > "$W/ctx-a/Dockerfile"
echo "hello from image b" > "$W/ctx-b/b.txt"
printf 'FROM %s\nCOPY b.txt /b.txt\nCMD ["cat","/b.txt"]\n' "$BASE" > "$W/ctx-b/Dockerfile"
docker build -q -t "$TAG/a:1.0" -t "$TAG/a:latest" "$W/ctx-a" >/dev/null
docker build -q -t "$TAG/b:2.0" "$W/ctx-b" >/dev/null
docker save "$TAG/a:1.0" "$TAG/a:latest" -o "$W/a.tar"
docker save "$TAG/b:2.0" -o "$W/b.tar"
docker save "$BASE" -o "$W/base.tar"
ok "images built and saved"

# --- package parsing --------------------------------------------------
"$T" "$MOD" inspect "$W/a.tar" > "$W/a.txt"
grep -qx "name=$TAG/a" "$W/a.txt" || die "name of a"
grep -qx "tag=1.0" "$W/a.txt" || die "tag of a"
grep -qx "attr.docker.alias=latest" "$W/a.txt" || die "second tag of a"
grep -qx "summary=test image a" "$W/a.txt" || die "label title"
grep -q "^rel.requires=busybox = " "$W/a.txt" || die "base image relation"
"$T" "$MOD" memory "$W/a.tar" | grep -q "memory roundtrip ok" || die "memory roundtrip"
# the manifest digest must equal the one docker itself reports
want=$(docker image inspect --format '{{.Id}}' "$TAG/a:1.0")
grep -q "attr.docker.manifest.digest=$want" "$W/a.txt" && ok "manifest digest preserved ($want)" \
    || echo "note: image id $want is not the manifest digest (image store reports an index or config id)"
# corrupt input must be rejected, not crash
head -c 3000 "$W/a.tar" > "$W/trunc.tar"
"$T" "$MOD" inspect "$W/trunc.tar" >/dev/null 2>&1 && die "truncated archive accepted"
ok "truncated archive rejected"

# --- storage layout + render ------------------------------------------
mkdir -p "$REPO/pool/$TAG/a/1.0" "$REPO/pool/$TAG/b/2.0" "$REPO/pool/busybox/1.36.1-musl"
cp "$W/a.tar" "$REPO/pool/$TAG/a/1.0/image.tar"
cp "$W/b.tar" "$REPO/pool/$TAG/b/2.0/image.tar"
cp "$W/base.tar" "$REPO/pool/busybox/1.36.1-musl/image.tar"
"$T" "$MOD" render "$REPO" "$TAG/b=stable" > "$W/render.txt"
cat "$W/render.txt"
grep -q "$TAG/a -> busybox" "$W/render.txt" || die "dependency graph edge"
test -f "$REPO/v2/_catalog" || die "catalog"
grep -q "\"$TAG/a\"" "$REPO/v2/_catalog" || die "catalog content"
grep -q '"tags":\["1.0","latest"\]' "$REPO/v2/$TAG/a/tags/list" || die "tags list a"
grep -q '"stable"' "$REPO/v2/$TAG/b/tags/list" || die "alias tag"
cmp "$REPO/v2/$TAG/b/manifests/2.0" "$REPO/v2/$TAG/b/manifests/stable" || die "alias manifest"
for f in "$REPO"/v2/*/*/blobs/sha256:* "$REPO"/v2/*/blobs/sha256:*; do
    [ -f "$f" ] || continue
    h=$(sha256sum "$f" | cut -d' ' -f1)
    [ "sha256:$h" = "$(basename "$f")" ] || die "blob digest mismatch $f"
done
ok "rendered tree verified (all blob digests match)"
"$T" "$MOD" mload "$REPO/v2/_catalog" | grep -q "$TAG/b" || die "mload catalog"
"$T" "$MOD" mload "$REPO/v2/$TAG/a/tags/list" | grep -q "latest" || die "mload tags"
ok "index mload"
# re-render is idempotent
"$T" "$MOD" render "$REPO" "$TAG/b=stable" | grep -q "written=0" || die "re-render not idempotent"
ok "re-render idempotent"

# --- build from model -------------------------------------------------
"$T" "$MOD" build "$W/built.tar" "$TAG/built" 0.1 /etc/built.txt "built content" | grep -q built || die "build"
docker load -i "$W/built.tar" >/dev/null || die "docker load of built image"
docker image inspect "$TAG/built:0.1" >/dev/null || die "built image not loaded"
ok "image built from package model loads into docker"

# --- serve + pull -----------------------------------------------------
mkdir -p "$W/nginx/logs" "$W/nginx/tmp"
sed -e "/listen 80;/c\\    listen 127.0.0.1:$PORT;" \
    -e "s|root /var/lib/repoctl/docker/images;|root $REPO;|" \
    -e "/server_name/d" "$HERE/nginx-registry.conf.example" > "$W/nginx/server.conf"
cat > "$W/nginx/nginx.conf" <<NGX
worker_processes 1;
pid $W/nginx/nginx.pid;
error_log $W/nginx/logs/error.log;
events { worker_connections 64; }
http {
    access_log $W/nginx/logs/access.log;
    client_body_temp_path $W/nginx/tmp/body;
    proxy_temp_path $W/nginx/tmp/proxy;
    fastcgi_temp_path $W/nginx/tmp/fcgi;
    uwsgi_temp_path $W/nginx/tmp/uwsgi;
    scgi_temp_path $W/nginx/tmp/scgi;
    include $W/nginx/server.conf;
}
NGX
/usr/sbin/nginx -p "$W/nginx" -c "$W/nginx/nginx.conf"
cleanup() {
    kill "$(cat "$W/nginx/nginx.pid" 2>/dev/null)" 2>/dev/null || true
    docker rmi -f "$TAG/a:1.0" "$TAG/a:latest" "$TAG/b:2.0" "$TAG/built:0.1" \
        "$REG/$TAG/a:1.0" "$REG/$TAG/a:latest" "$REG/$TAG/b:stable" >/dev/null 2>&1 || true
}
trap cleanup EXIT
sleep 0.5
curl -fsS "http://$REG/v2/" | grep -q '{}' || die "/v2/ endpoint"
docker rmi -f "$TAG/a:1.0" "$TAG/a:latest" "$TAG/b:2.0" >/dev/null
docker pull -q "$REG/$TAG/a:1.0" >/dev/null || die "docker pull a:1.0"
out=$(docker run --rm "$REG/$TAG/a:1.0")
[ "$out" = "hello from image a" ] || die "run a: $out"
docker pull -q "$REG/$TAG/a:latest" >/dev/null || die "docker pull a:latest"
docker pull -q "$REG/$TAG/b:stable" >/dev/null || die "docker pull alias b:stable"
out=$(docker run --rm "$REG/$TAG/b:stable")
[ "$out" = "hello from image b" ] || die "run b: $out"
dig=$(grep '^attr.docker.manifest.digest=' "$W/a.txt" | cut -d= -f2)
docker pull -q "$REG/$TAG/a@$dig" >/dev/null || die "pull by digest"
ok "docker pull/run through nginx works (tag, second tag, alias, digest)"
"$HERE/layers.sh" "$B" "$W" "$TAG" "$BASE"
echo "ALL DOCKER MODULE TESTS PASSED"
