#!/usr/bin/env bash
# repoctlws test: auth (Basic/config, JWT HS256 + RS256), RBAC, ACL, REST mapping.
#   tests/e2e/ws.sh <build-dir> <work-dir> [pkg-dir]
set -u
B=$1; W=$2; P=${3:-}
rm -rf "$W"; mkdir -p "$W"
if [ -z "$P" ]; then P="$W.pkgs"; "$(dirname "$0")/mkpkgs.sh" "$B" "$P" >/dev/null || exit 1; fi
fail=0
check() { if eval "$2"; then echo "ok   - $1"; else echo "FAIL - $1"; fail=1; fi; }
b64url() { openssl base64 -A | tr '+/' '-_' | tr -d '='; }

cat > "$W/repoctld.conf" <<CONF
daemon { root $W/root; socket $W/repoctld.sock; repository_dir $W/conf.d; }
modules { deb $B/src/modules/deb/libdeb.so; }
repository bookworm { format deb; path deb/bookworm; distribution bookworm; }
repository prod-main { format deb; path deb/prod; distribution stable; }
include conf.d/*.conf;
CONF
mkdir -p "$W/conf.d"
PORT=$((20000 + RANDOM % 20000))
ADMIN_HASH=$(openssl passwd -6 'admin-secret')
CI_HASH=$(openssl passwd -6 'ci-secret')
READ_HASH=$(openssl passwd -6 'reader-secret')
openssl genrsa -out "$W/idp.key" 2048 2>/dev/null
openssl rsa -in "$W/idp.key" -pubout -out "$W/idp.pub" 2>/dev/null
cat > "$W/repoctlws.conf" <<CONF
server {
    listen 127.0.0.1:$PORT;
    listen unix:$W/ws.sock;
    repoctld $W/repoctld.sock;
    max_body 64m;
    repo_url "https://{name}.repo.test/";
}
auth {
    realm "repoctl test";
    basic on;
    pam_service off;
    oauth {
        issuer https://idp.example;
        audience repoctl;
        public_key $W/idp.pub;
        user_claim preferred_username;
        groups_claim groups;
    }
}
users {
    user admin { password "$ADMIN_HASH"; roles admin; }
    user ci    { password "$CI_HASH"; groups ci-bots; }
    user eve   { password "$READ_HASH"; }
}
roles {
    group ci-bots maintainer;
    group release-managers admin;
    default reader;
}
acl {
    deny  role:maintainer upload,delete,disable prod-*;
    allow user:eve search *;
}
CONF
"$B/src/repoctld/repoctld" -c "$W/repoctld.conf" > "$W/d.log" 2>&1 & DP=$!
"$B/src/repoctlws/repoctlws" -c "$W/repoctlws.conf" > "$W/ws.log" 2>&1 & WP=$!
trap 'kill $DP $WP 2>/dev/null' EXIT
for i in $(seq 50); do curl -s "http://127.0.0.1:$PORT/" >/dev/null 2>&1 && break; sleep 0.1; done
U="http://127.0.0.1:$PORT/api/v1"
code() { curl -s -o "$W/out.json" -w '%{http_code}' "$@"; }

check "no credentials -> 401 + Basic challenge" '[ "$(code $U/repos)" = 401 ] && curl -s -D - -o /dev/null $U/repos | grep -qi "www-authenticate: Basic"'
check "wrong password -> 401" '[ "$(code -u admin:nope $U/repos)" = 401 ]'
check "admin lists repos" '[ "$(code -u admin:admin-secret $U/repos)" = 200 ] && grep -q bookworm "$W/out.json"'
check "whoami shows role from config" 'code -u ci:ci-secret $U/whoami >/dev/null; grep -q "\"maintainer\"" "$W/out.json"'
deb=$(ls "$P"/*.deb | head -1)
check "maintainer uploads via curl -T" '[ "$(code -u ci:ci-secret -T "$deb" $U/repos/bookworm/packages/)" = 200 ] && grep -q "\"ok\":true" "$W/out.json"'
check "duplicate upload -> 409" '[ "$(code -u ci:ci-secret -T "$deb" $U/repos/bookworm/packages/)" = 409 ]'
check "ACL denies maintainer upload to prod-*" '[ "$(code -u ci:ci-secret -T "$deb" $U/repos/prod-main/packages/)" = 403 ]'
check "admin may upload to prod-*" '[ "$(code -u admin:admin-secret -T "$deb" $U/repos/prod-main/packages/)" = 200 ]'
check "reader cannot upload" '[ "$(code -u eve:reader-secret -T "$deb" $U/repos/bookworm/packages/)" = 403 ]'
check "reader lists packages (JSON array)" '[ "$(code -u eve:reader-secret $U/repos/bookworm/packages)" = 200 ] && grep -q "\"data\":\[{" "$W/out.json"'
check "package = name: rows carry a version count" 'python3 -c "import json,sys;d=json.load(open(sys.argv[1]));r=d[\"data\"][0];assert int(r[\"versions\"])>=1 and r[\"latest\"];assert d[\"message\"].startswith(\"total=\")" "$W/out.json"'
check "packages ?limit=1 paginates" '[ "$(code -u eve:reader-secret "$U/repos/bookworm/packages?limit=1")" = 200 ] && python3 -c "import json,sys;assert len(json.load(open(sys.argv[1]))[\"data\"])==1" "$W/out.json"'
check "files listing (one row per stored file)" '[ "$(code -u eve:reader-secret $U/repos/bookworm/files)" = 200 ]'
name=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["data"][0]["name"])' "$W/out.json")
ver=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["data"][0]["version"])' "$W/out.json")
check "status" '[ "$(code -u eve:reader-secret $U/status)" = 200 ] && grep -q "jobs.queued" "$W/out.json"'
deb2=$(ls "$P"/*.deb | sed -n 2p)
check "async upload -> 202 + job id" '[ "$(code -u ci:ci-secret -T "$deb2" "$U/repos/bookworm/packages/$(basename "$deb2")?async=1")" = 202 ] && grep -q "\"job\"" "$W/out.json"'
job=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["data"]["job"])' "$W/out.json")
check "GET /jobs/{id}?wait=1 -> done" '[ "$(code -u eve:reader-secret "$U/jobs/$job?wait=1")" = 200 ] && python3 -c "import json,sys;assert json.load(open(sys.argv[1]))[\"data\"][\"state\"]==\"done\"" "$W/out.json"'
check "GET /jobs lists it" '[ "$(code -u eve:reader-secret "$U/jobs")" = 200 ] && grep -q "\"register\"" "$W/out.json"'
check "show returns an object" '[ "$(code -u eve:reader-secret "$U/repos/bookworm/packages/$name/$ver")" = 200 ] && python3 -c "import json,sys;d=json.load(open(sys.argv[1]))[\"data\"];assert d[\"name\"]==\"$name\"" "$W/out.json"'
check "search" '[ "$(code -u eve:reader-secret "$U/search?q=$name")" = 200 ]'
check "next-version" '[ "$(code -u ci:ci-secret "$U/repos/bookworm/packages/$name/next-version")" = 200 ]'
check "alias via PUT" '[ "$(code -u ci:ci-secret -X PUT "$U/repos/bookworm/packages/$name/aliases/stable?version=$ver")" = 200 ]'
check "graph is text/vnd or text" 'code -u eve:reader-secret "$U/repos/bookworm/graph" >/dev/null; grep -q digraph "$W/out.json"'
check "reader cannot delete" '[ "$(code -u eve:reader-secret -X DELETE "$U/repos/bookworm/packages/$name/$ver")" = 403 ]'
check "maintainer cannot delete (admin only)" '[ "$(code -u ci:ci-secret -X DELETE "$U/repos/bookworm/packages/$name/$ver")" = 403 ]'
check "admin deletes" '[ "$(code -u admin:admin-secret -X DELETE "$U/repos/bookworm/packages/$name/$ver")" = 200 ]'
check "unknown package -> 404" '[ "$(code -u admin:admin-secret "$U/repos/bookworm/packages/nope/1.0")" = 404 ]'
check "unknown route -> 404" '[ "$(code -u admin:admin-secret "$U/nope")" = 404 ]'
check "UNIX socket listener" '[ "$(curl -s -o /dev/null -w "%{http_code}" --unix-socket "$W/ws.sock" -u admin:admin-secret http://x/api/v1/ping)" = 200 ]'

# JWT (RS256): group claim maps to admin via roles{}
now=$(date +%s)
hdr=$(printf '{"alg":"RS256","typ":"JWT"}' | b64url)
mk() { local pl; pl=$(printf '%s' "$1" | b64url); printf '%s.%s.%s' "$hdr" "$pl" "$(printf '%s.%s' "$hdr" "$pl" | openssl dgst -sha256 -sign "$W/idp.key" -binary | b64url)"; }
good=$(mk "{\"iss\":\"https://idp.example\",\"aud\":[\"repoctl\"],\"exp\":$((now+300)),\"preferred_username\":\"alice\",\"groups\":[\"/release-managers\"]}")
expired=$(mk "{\"iss\":\"https://idp.example\",\"aud\":\"repoctl\",\"exp\":$((now-3600)),\"preferred_username\":\"alice\"}")
wrongaud=$(mk "{\"iss\":\"https://idp.example\",\"aud\":\"other\",\"exp\":$((now+300)),\"preferred_username\":\"alice\"}")
tampered="${good%.*}.$(printf 'xxxx' | b64url)"
none="$(printf '{"alg":"none"}' | b64url).$(printf '{"preferred_username":"alice","exp":%s}' $((now+300)) | b64url)."
check "JWT RS256 accepted, group -> admin" 'code -H "Authorization: Bearer $good" $U/whoami >/dev/null; grep -q "\"admin\"" "$W/out.json" && grep -q "\"oauth\"" "$W/out.json"'
check "JWT expired -> 401" '[ "$(code -H "Authorization: Bearer $expired" $U/repos)" = 401 ]'
check "JWT wrong audience -> 401" '[ "$(code -H "Authorization: Bearer $wrongaud" $U/repos)" = 401 ]'
check "JWT bad signature -> 401" '[ "$(code -H "Authorization: Bearer $tampered" $U/repos)" = 401 ]'
check "JWT alg=none -> 401" '[ "$(code -H "Authorization: Bearer $none" $U/repos)" = 401 ]'
check "Negotiate garbage -> 401" '[ "$(code -H "Authorization: Negotiate YWJj" $U/repos)" = 401 ]'
check "oversized header -> 431" '[ "$(curl -s -o /dev/null -w "%{http_code}" -H "X-Big: $(head -c 70000 /dev/zero | tr "\0" a)" $U/ping)" = 431 ]'

check "XHR 401 has no Basic challenge (no browser popup)" '! curl -s -D - -o /dev/null -H "X-Requested-With: XMLHttpRequest" $U/repos | grep -qi "www-authenticate: Basic"'
check "config exposes repo_url" 'code -u eve:reader-secret $U/config >/dev/null; grep -q "{name}.repo.test" "$W/out.json"'
check "show: repeated keys become arrays" 'code -u admin:admin-secret -T "$deb" "$U/repos/bookworm/packages/$(basename "$deb")?force=1" >/dev/null; n=$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))[\"data\"][\"name\"])" "$W/out.json"); v=$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))[\"data\"][\"version\"])" "$W/out.json"); code -u admin:admin-secret "$U/repos/bookworm/packages/$n/$v" >/dev/null; python3 -c "import json,sys;d=json.load(open(sys.argv[1]))[\"data\"];assert isinstance(d[\"attr.file.sha256\"],str);assert any(isinstance(x,list) for x in d.values())" "$W/out.json"'
check "create repo from JSON (admin)" '[ "$(code -u admin:admin-secret -H "Content-Type: application/json" -d "{\"name\":\"trixie\",\"format\":\"deb\",\"attrs\":{\"distribution\":\"trixie\",\"architectures\":[\"amd64\",\"arm64\"]}}" $U/repos)" = 200 ] && grep -q "architectures \"amd64 arm64\"" "$W/conf.d/trixie.conf"'
check "maintainer cannot create repos" '[ "$(code -u ci:ci-secret -d "{\"name\":\"x\",\"format\":\"deb\"}" $U/repos)" = 403 ]'
check "bad JSON -> 400" '[ "$(code -u admin:admin-secret -d "{nope" $U/repos)" = 400 ]'
mig=$(basename "$deb" | sed 's/_.*//')
check "migrate: maintainer copies into trixie" '[ "$(code -u ci:ci-secret -X POST "$U/repos/bookworm/packages/$mig/migrate?to=trixie")" = 200 ] && grep -q "\"copied\"" "$W/out.json"'
check "migrate: ACL deny upload on prod-* -> 403" '[ "$(code -u ci:ci-secret -X POST "$U/repos/bookworm/packages/$mig/migrate?to=prod-main")" = 403 ]'
check "migrate: move needs delete (maintainer -> 403)" '[ "$(code -u ci:ci-secret -X POST "$U/repos/trixie/packages/$mig/migrate?to=prod-main&move=1")" = 403 ]'
check "migrate: admin moves trixie -> prod-main" '[ "$(code -u admin:admin-secret -X POST "$U/repos/trixie/packages/$mig/migrate?to=prod-main&move=1&force=1")" = 200 ] && [ "$(code -u admin:admin-secret "$U/repos/trixie/packages/$mig")" = 200 ] && ! grep -q "\"$mig\"" "$W/out.json"'
check "migrate: missing ?to -> 400" '[ "$(code -u admin:admin-secret -X POST "$U/repos/bookworm/packages/$mig/migrate")" = 400 ]'
# editor (PATCH), groups, usage
ev=$(curl -s -u admin:admin-secret "$U/repos/bookworm/packages/$mig" | python3 -c "import json,sys;print(json.load(sys.stdin)['data'][0]['version'])")
check "PATCH edits package metadata" '[ "$(code -u ci:ci-secret -X PATCH -H "Content-Type: application/json" -d "{\"summary\":\"via REST\",\"requires\":[\"libc6 (>= 2.31)\",\"a | b\"]}" "$U/repos/bookworm/packages/$mig/$ev")" = 200 ] && code -u eve:reader-secret "$U/repos/bookworm/packages/$mig/$ev" >/dev/null && grep -q "via REST" "$W/out.json" && grep -q "b (alternative)" "$W/out.json"'
check "PATCH by reader -> 403" '[ "$(code -u eve:reader-secret -X PATCH -d "{\"summary\":\"x\"}" "$U/repos/bookworm/packages/$mig/$ev")" = 403 ]'
check "PATCH bad body -> 400" '[ "$(code -u ci:ci-secret -X PATCH -d "[1]" "$U/repos/bookworm/packages/$mig/$ev")" = 400 ]'
check "PUT group (meta, JSON members)" '[ "$(code -u ci:ci-secret -X PUT -d "{\"type\":\"meta\",\"name\":\"Kit\",\"packages\":[\"$mig\"]}" "$U/repos/bookworm/groups/kit")" = 200 ] && [ -s "$W/conf.d/bookworm.groups.conf" ]'
check "GET groups" '[ "$(code -u eve:reader-secret "$U/repos/bookworm/groups")" = 200 ] && python3 -c "import json,sys;d=json.load(open(sys.argv[1]));g=d[\"data\"][0];assert g[\"id\"]==\"kit\" and g[\"type\"]==\"meta\" and g[\"present\"]==\"1\"" "$W/out.json"'
check "packages?group= filters" '[ "$(code -u eve:reader-secret "$U/repos/bookworm/packages?group=kit")" = 200 ] && python3 -c "import json,sys;d=json.load(open(sys.argv[1]));assert [r[\"name\"] for r in d[\"data\"]]==[sys.argv[2]]" "$W/out.json" "$mig"'
check "DELETE group" '[ "$(code -u ci:ci-secret -X DELETE "$U/repos/bookworm/groups/kit")" = 200 ] && [ ! -e "$W/conf.d/bookworm.groups.conf" ]'
check "POST load?mode=pool (maintainer)" '[ "$(code -u ci:ci-secret -X POST "$U/repos/bookworm/load?mode=pool")" = 200 ] && grep -q "loaded 1" "$W/out.json"'
check "POST load by reader -> 403" '[ "$(code -u eve:reader-secret -X POST "$U/repos/bookworm/load")" = 403 ]'
check "POST load bad mode -> 400" '[ "$(code -u ci:ci-secret -X POST "$U/repos/bookworm/load?mode=nope")" = 400 ]'
# login cache (auth.cache): a cached good login never admits a wrong password
check "login cache: repeated good login" '[ "$(code -u eve:reader-secret "$U/ping")" = 200 ] && [ "$(code -u eve:reader-secret "$U/ping")" = 200 ]'
check "login cache: wrong password still rejected" '[ "$(code -u eve:wrong-secret "$U/ping")" = 401 ]'
check "login cache: other user not mixed up" '[ "$(code -u eve:ci-secret "$U/ping")" = 401 ] && code -u ci:ci-secret "$U/whoami" >/dev/null && grep -q "\"user\":\"ci\"" "$W/out.json"'
check "auth cache directive validated" 'sed "s/^auth {/auth {\n    cache nope;/" "$W/repoctlws.conf" > "$W/bad-ws.conf" && ! "$B/src/repoctlws/repoctlws" -t -c "$W/bad-ws.conf" >/dev/null 2>&1 && sed "s/^auth {/auth {\n    cache 60 100;/" "$W/repoctlws.conf" > "$W/ok-ws.conf" && "$B/src/repoctlws/repoctlws" -t -c "$W/ok-ws.conf" >/dev/null 2>&1'
check "GET /usage" '[ "$(code -u eve:reader-secret "$U/usage")" = 200 ] && grep -q "\"message\":\"used=" "$W/out.json" && grep -q "\"repository\":\"bookworm\"" "$W/out.json"'
check "delete repo" '[ "$(code -u admin:admin-secret -X DELETE "$U/repos/trixie?purge=1")" = 200 ]'

if [ $fail -eq 0 ]; then echo "ALL WS TESTS PASSED"; else echo "WS TESTS FAILED (logs in $W)"; fi
exit $fail
