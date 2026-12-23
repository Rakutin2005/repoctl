#!/usr/bin/env bash
# UI deployment test: nginx (packaging/nginx/repoctl.conf) + repoctlws + repoctld.
#   tests/e2e/ui.sh <build-dir> <work-dir>
# Needs nginx, node >= 22 and a built UI (ui/dist).
set -u
B=$1; W=$2
HERE=$(cd "$(dirname "$0")" && pwd); TOP=$(cd "$HERE/../.." && pwd)
rm -rf "$W"; mkdir -p "$W/conf.d" "$W/ngx/logs"
fail=0
check() { if eval "$2"; then echo "ok   - $1"; else echo "FAIL - $1"; fail=1; fi; }
[ -f "$TOP/ui/dist/index.html" ] || { echo "ui/dist missing: cd ui && npm run build"; exit 1; }
"$HERE/mkpkgs.sh" "$B" "$W/pkgs" >/dev/null || exit 1

PORT=$((20000 + RANDOM % 20000)); WSPORT=$((PORT + 1))
cat > "$W/repoctld.conf" <<CONF
daemon { root $W/root; socket $W/d.sock; repository_dir $W/conf.d; }
modules { deb $B/src/modules/deb/libdeb.so; docker $B/src/modules/docker/libdocker.so; }
repository bookworm { format deb; distribution bookworm; }
repository images { format docker; }
include conf.d/*.conf;
CONF
HASH=$(openssl passwd -6 admin-secret)
cat > "$W/repoctlws.conf" <<CONF
server { listen 127.0.0.1:$WSPORT; repoctld $W/d.sock; repo_url "https://{name}.repo.test/"; }
auth { basic on; pam_service off; }
users { user admin { password "$HASH"; roles admin; } }
CONF
# production nginx config with test domain, port and paths
sed -e "s/repo\\\\.srv\\\\.int/repo\\\\.test/g; s/repo\\.srv\\.int/repo.test/g" \
    -e "s#listen 443 ssl;#listen 127.0.0.1:$PORT;#; /listen \\[::\\]/d; /ssl_certificate/d; /http2 on;/d" \
    -e "s#/usr/share/repoctl/ui#$TOP/ui/dist#; s#/var/lib/repoctl/repos#$W/root/repos#" \
    -e "s#http://127.0.0.1:8080#http://127.0.0.1:$WSPORT#" \
    "$TOP/packaging/nginx/repoctl.conf" | awk '/^# -+ HTTP -> HTTPS/{exit} {print}' > "$W/ngx/sites.conf"
cat > "$W/ngx/nginx.conf" <<CONF
pid $W/ngx/nginx.pid;
error_log $W/ngx/logs/error.log;
events {}
http {
    include /etc/nginx/mime.types;
    access_log off;
    client_body_temp_path $W/ngx/body; proxy_temp_path $W/ngx/proxy;
    fastcgi_temp_path $W/ngx/fcgi; uwsgi_temp_path $W/ngx/uwsgi; scgi_temp_path $W/ngx/scgi;
    include $W/ngx/sites.conf;
}
CONF
# the UI server must catch requests without a matching Host (default_server)
sed -i "0,/listen 127.0.0.1:$PORT;/s//listen 127.0.0.1:$PORT default_server;/" "$W/ngx/sites.conf"
nginx -t -p "$W/ngx" -c "$W/ngx/nginx.conf" >/dev/null 2>&1 || { nginx -t -p "$W/ngx" -c "$W/ngx/nginx.conf"; exit 1; }

"$B/src/repoctld/repoctld" -c "$W/repoctld.conf" > "$W/d.log" 2>&1 & DP=$!
"$B/src/repoctlws/repoctlws" -c "$W/repoctlws.conf" > "$W/ws.log" 2>&1 & WP=$!
nginx -p "$W/ngx" -c "$W/ngx/nginx.conf"
trap 'kill $DP $WP 2>/dev/null; nginx -p "$W/ngx" -c "$W/ngx/nginx.conf" -s stop 2>/dev/null' EXIT
for i in $(seq 50); do curl -s "http://127.0.0.1:$PORT/" >/dev/null 2>&1 && [ -S "$W/d.sock" ] && break; sleep 0.1; done
U="http://127.0.0.1:$PORT"
R="$B/src/repoctl/repoctl -s $W/d.sock -q"

check "UI index served" 'curl -fsS -H "Host: repo.test" $U/ | grep -q "<div id=\"root\">"'
asset=$(grep -o '/assets/[^"]*\.js' "$TOP/ui/dist/index.html" | head -1)
check "UI asset served with immutable caching" 'curl -fsS -D - -o /dev/null -H "Host: repo.test" "$U$asset" | grep -qi "immutable"'
check "UI deep link falls back to index.html" 'curl -fsS -H "Host: repo.test" "$U/some/path" | grep -q "id=\"root\""'
check "CSP header on UI" 'curl -fsS -D - -o /dev/null -H "Host: repo.test" $U/ | grep -qi "content-security-policy"'
check "API proxied" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "Host: repo.test" $U/api/v1/repos)" = 401 ]'
for f in "$W"/pkgs/*.deb; do $R upload bookworm "$f"; done
$R upload images "$W/pkgs/a.tar"
check "repository vhost: bookworm.repo.test -> repos/bookworm" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "Host: bookworm.repo.test" $U/dists/bookworm/Release)" = 200 ]'
check "pool file downloadable" 'curl -fsS -H "Host: bookworm.repo.test" "$U/$($R -r list bookworm --files | awk -F"\t" "NR==3{print \$5}")" -o /dev/null'
check "unknown repository -> 404" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "Host: nope.repo.test" $U/)" = 404 ]'
first=$($R -r list bookworm --files | awk -F'\t' 'NR==3{print $1" "$2}')
$R disable bookworm $first
check "disabled version is not downloadable" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "Host: bookworm.repo.test" "$U/pool/${first% *}/${first#* }.disabled/")" = 403 ]'
$R enable bookworm $first
check "hidden staging dir denied" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "Host: bookworm.repo.test" $U/.incoming/)" = 403 ]'
check "writes refused on repository vhost" '[ "$(curl -s -o /dev/null -w "%{http_code}" -X PUT -d x -H "Host: bookworm.repo.test" $U/pool/x)" = 403 ]'
check "docker: images.repo.test/v2/ answers {}" '[ "$(curl -fsS -H "Host: images.repo.test" $U/v2/)" = "{}" ]'
check "docker: manifest content type" 'curl -fsS -D - -o /dev/null -H "Host: images.repo.test" $U/v2/a/manifests/1.0 | grep -qi "application/vnd.oci.image.manifest.v1+json"'
check "docker: blob digest header" 'b=$(ls "$W"/root/repos/images/v2/a/blobs | head -1); curl -fsS -D - -o /dev/null -H "Host: images.repo.test" "$U/v2/a/blobs/$b" | grep -qi "docker-content-digest: $b"'
echo "--- UI API client (ui/src/api.ts) through nginx"
node --experimental-transform-types --no-warnings "$HERE/ui_api.mts" "$U" admin admin-secret "$(ls "$W"/pkgs/*.deb | head -1)" || fail=1

if [ $fail -eq 0 ]; then echo "ALL UI DEPLOYMENT TESTS PASSED"; else echo "UI TESTS FAILED (logs in $W)"; fi
exit $fail
