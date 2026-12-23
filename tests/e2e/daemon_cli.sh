#!/usr/bin/env bash
# End-to-end test: repoctld + repoctl with real packages.
#   tests/e2e/daemon_cli.sh <build-dir> <work-dir> [pkg-dir]
# [pkg-dir] must contain *.deb, *.pkg.tar.* and docker image tars (a.tar, b.tar);
# when omitted, packages are generated with tests/e2e/mkpkgs.sh.
set -u
B=$1; W=$2; P=${3:-}
rm -rf "$W"; mkdir -p "$W/conf.d"
if [ -z "$P" ]; then P="$W.pkgs"; "$(dirname "$0")/mkpkgs.sh" "$B" "$P" >/dev/null || exit 1; fi
fail=0
check() { if eval "$2"; then echo "ok   - $1"; else echo "FAIL - $1"; fail=1; fi; }

cat > "$W/repoctld.conf" <<CONF
daemon {
    root $W/root;
    socket $W/repoctld.sock;
    repository_dir $W/conf.d;
    max_upload 512m;
    log_level debug;
}
modules {
    rpm    $B/src/modules/rpm/librpm.so;
    deb    $B/src/modules/deb/libdeb.so;
    pacman $B/src/modules/pacman/libpacman.so;
    docker $B/src/modules/docker/libdocker.so;
}
repository bookworm {
    format deb;
    path deb;
    distribution bookworm;
    component main;
    origin "Test Org";
    architectures amd64;
}
repository arch { format pacman; db_name custom; }
repository images { format docker; path docker; }
repository el9 { format rpm; path rpm/el9; }
include conf.d/*.conf;
CONF
"$B/src/repoctld/repoctld" -c "$W/repoctld.conf" > "$W/daemon.log" 2>&1 &
DPID=$!
trap 'kill $DPID 2>/dev/null' EXIT
for i in $(seq 50); do [ -S "$W/repoctld.sock" ] && break; sleep 0.1; done
R="$B/src/repoctl/repoctl -c $W/repoctld.conf"

check "ping answers at once" '$R -r ping | head -1 | grep -q "^OK pong"'
check "status" '$R status | grep -q "^repositories"'
for f in "$P"/*.deb; do check "upload $(basename "$f")" "$R -q upload bookworm '$f' >/dev/null"; done
first_deb=$(ls "$P"/*.deb | head -1)
check "duplicate upload is rejected (EEXIST=6)" "$R upload bookworm '$first_deb' 2>/dev/null; [ \$? -eq 6 ]"
check "forced re-upload" "$R -q upload bookworm '$first_deb' --force >/dev/null"
for f in "$P"/*.pkg.tar.*; do check "upload $(basename "$f")" "$R -q upload arch '$f' >/dev/null"; done
check "wrong format is rejected" "! $R upload bookworm \"\$(ls $P/*.pkg.tar.* | head -1)\" 2>/dev/null"
for f in "$P"/a.tar "$P"/b.tar; do check "upload $(basename "$f")" "$R -q upload images '$f' >/dev/null"; done

for f in "$P"/*.rpm; do
    [ -e "$f" ] || continue
    check "upload $(basename "$f")" "$R -q upload el9 '$f'"
    check "rpm repomd.xml" "grep -q '<data type=\"primary\">' '$W/root/rpm/el9/repodata/repomd.xml'"
done
check "deb Release exists" '[ -s "$W/root/deb/dists/bookworm/Release" ]'
check "deb Packages lists every package" '[ "$(grep -c ^Package: "$W/root/deb/dists/bookworm/main/binary-amd64/Packages")" -eq "$(ls "$P"/*.deb | wc -l)" ]'
check "pacman db exists" '[ -s "$W/root/repos/arch/os/x86_64/custom.db.tar.gz" ]'
check "docker catalog exists" 'grep -q repositories "$W/root/docker/v2/_catalog"'

name=$($R -r list bookworm --files | awk -F'\t' 'NR==3{print $1}')
ver=$($R -r list bookworm --files | awk -F'\t' 'NR==3{print $2}')
names=$(ls "$P"/*.deb | xargs -n1 basename | sed 's/_.*//' | sort -u | wc -l)
check "list = one row per package name ($names)" "[ \"\$($R -r list bookworm | grep -vc '^[#O]')\" -eq $names ]"
check "list names: version count column" "$R -r list bookworm | awk -F'\t' 'NR==3{exit !(\$2>=1)}'"
check "list --limit 1" "[ \"\$($R -r list bookworm --limit 1 | grep -vc '^[#O]')\" -eq 1 ]"
check "list <repo> <name> = versions" "$R -r list bookworm '$name' | grep -q '$ver'"
check "show $name $ver" "$R show bookworm '$name' '$ver' | grep -q '^name'"
check "files" "$R -r files bookworm '$name' '$ver' | grep -q '^OK'"
check "deps" "$R -r deps bookworm '$name' | grep -q '^#kind'"
check "search" "$R search '*' '$name' | grep -q '$name'"
check "graph dot" "$R graph bookworm | grep -q digraph"
check "summary" "$R summary bookworm | grep -q packages:"
check "disable" "$R -q disable bookworm '$name' '$ver'"
check "disabled package leaves Packages" "! grep -q '^Package: $name\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "file still on disk while disabled" "ls '$W'/root/deb/pool/'$name'/*.disabled >/dev/null"
check "enable" "$R -q enable bookworm '$name' '$ver'"
check "package back in Packages" "grep -q '^Package: $name\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "alias" "$R -q alias bookworm '$name' stable '$ver'"
check "alias is a symlink" "[ -L '$W/root/deb/pool/$name/stable' ]"
check "show via alias" "$R show bookworm '$name' stable | grep -q '$name'"
check "increment" "$R -r increment bookworm '$name' | head -1 | grep -q '^OK '"
check "unalias" "$R -q unalias bookworm '$name' stable"
img=$($R -r list images --files | awk -F'\t' 'NR==3{print $1}')
tag=$($R -r list images --files | awk -F'\t' 'NR==3{print $2}')
check "docker alias becomes a tag ($img:$tag -> beta)" "$R -q alias images '$img' beta '$tag' && grep -q beta '$W/root/docker/v2/$img/tags/list'"
check "delete version" "$R -q delete bookworm '$name' '$ver'"
check "deleted from disk" "[ ! -e '$W/root/deb/pool/$name' ]"
# asynchronous registration: the upload returns a job id at once
second_deb=$(ls "$P"/*.deb | sed -n 2p)
job=$($R -r upload bookworm "$second_deb" --force --async | awk 'NR==1{print $3}')
check "async upload returns a job id ($job)" "[ -n '$job' ] && [ '$job' -gt 0 ]"
check "job --wait reports done" "$R -r job '$job' --wait | head -1 | grep -q '^OK done'"
check "jobs lists the registration" "$R -r jobs bookworm | awk -F'\t' '\$1==$job && \$2==\"register\"' | grep -q ."
# parallel uploads into one repository are batched; ping stays instant meanwhile
pids=""
for f in "$P"/*.deb; do $R -q upload bookworm "$f" --force & pids="$pids $!"; done
t0=$(date +%s%N); $R -q ping; t1=$(date +%s%N)
for p in $pids; do wait $p; done
check "ping during parallel uploads < 500 ms ($(( (t1-t0)/1000000 )) ms)" "[ $(( (t1-t0)/1000000 )) -lt 500 ]"
check "all parallel uploads registered" '[ "$(grep -c ^Package: "$W/root/deb/dists/bookworm/main/binary-amd64/Packages")" -eq "$(ls "$P"/*.deb | wc -l)" ]'
check "no *.rndr-progress left" "[ -z \"\$(find '$W/root' -name '*.rndr-progress')\" ]"
check "unknown repo -> ENOENT(4)" "$R list nope 2>/dev/null; [ \$? -eq 4 ]"
check "path traversal rejected" "! $R delete bookworm '../../etc' 2>/dev/null"
check "repo-create" "$R -q repo-create extra deb distribution=trixie component=main architectures=amd64"
check "repo-create wrote nginx-style config" "grep -q 'distribution trixie;' '$W/conf.d/extra.conf'"
check "new repo is live" "$R repos | grep -q extra"
check "upload into new repo" "$R -q upload extra '$first_deb'"
check "trixie Release" "[ -s '$W/root/repos/extra/dists/trixie/Release' ]"
# migration between repositories (1.3.0)
first_name=$(basename "$first_deb" | sed 's/_.*//')
mname=$($R -r list bookworm --files | awk -F'\t' -v f="$first_name" 'NR>2 && $1!=f{print $1; exit}')
check "migrate copy bookworm -> extra ($mname)" "$R -q migrate bookworm extra '$mname'"
check "migrated package is in the extra index" "grep -q '^Package: $mname\$' '$W/root/repos/extra/dists/trixie/main/binary-amd64/Packages'"
check "copy keeps the source" "grep -q '^Package: $mname\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "migrate again -> EEXIST(6)" "$R migrate bookworm extra '$mname' 2>/dev/null; [ \$? -eq 6 ]"
check "migrate --force replaces" "$R -q migrate bookworm extra '$mname' --force"
check "cross-format migrate rejected" "! $R migrate bookworm arch '$mname' 2>/dev/null"
check "unknown package -> ENOENT(4)" "$R migrate bookworm extra no-such-pkg 2>/dev/null; [ \$? -eq 4 ]"
img2=$($R -r list images --files | awk -F'\t' 'NR==4{print $1}')
tag2=$($R -r list images --files | awk -F'\t' 'NR==4{print $2}')
check "repo-create images2 (docker)" "$R -q repo-create images2 docker"
check "migrate --move docker $img2:$tag2" "$R -q migrate images images2 '$img2' '$tag2' --move"
check "image served from images2" "grep -q '\"$tag2\"' '$W/root/repos/images2/v2/$img2/tags/list'"
check "image layers stored in images2" "[ \"\$(ls '$W/root/repos/images2/blobs/sha256' | wc -l)\" -ge 2 ]"
check "image gone from images" "! grep -qs '\"$tag2\"' '$W/root/docker/v2/$img2/tags/list'"
check "move back images2 -> images" "$R -q migrate images2 images '$img2' '$tag2' --move"
check "image back in images" "grep -q '\"$tag2\"' '$W/root/docker/v2/$img2/tags/list'"
check "repo-delete images2" "$R -q repo-delete images2 purge"
# package editor (1.4.0): metadata rewritten inside the file, payload kept
ename=$($R -r list bookworm --files | awk -F'\t' 'NR==3{print $1}')
ever=$($R -r list bookworm --files | awk -F'\t' 'NR==3{print $2}')
efile=$($R -r list bookworm --files | awk -F'\t' 'NR==3{print $5}')
dpkg-deb --fsys-tarfile "$W/root/deb/$efile" | md5sum > "$W/payload.before"
check "edit summary + requires ($ename $ever)" "$R -q edit bookworm '$ename' '$ever' 'summary=Edited by repoctl' 'requires=libc6 (>= 2.31)'"
check "edited fields visible in SHOW" "$R show bookworm '$ename' '$ever' | grep -q '^summary.*Edited by repoctl' && $R show bookworm '$ename' '$ever' | grep -q '^requires.*libc6'"
check "edited fields in the stored .deb" "dpkg-deb -f '$W/root/deb/$efile' Description | grep -q 'Edited by repoctl' && dpkg-deb -f '$W/root/deb/$efile' Depends | grep -q 'libc6 (>= 2.31)'"
check "payload unchanged by edit" "dpkg-deb --fsys-tarfile '$W/root/deb/$efile' | md5sum | cmp -s - '$W/payload.before'"
check "edited stanza in Packages" "awk '/^Package: $ename\$/{p=1} p&&/^Description:/{print; exit}' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages' | grep -q 'Edited by repoctl'"
check "edit version -> new version, old kept" "$R -q edit bookworm '$ename' '$ever' 'version=$ever.1' && $R -r list bookworm '$ename' | grep -q '$ever.1' && $R -r list bookworm '$ename' | awk -F'\t' '\$2==\"$ever\"' | grep -q ."
check "edit unknown field -> EINVAL" "! $R edit bookworm '$ename' '$ever' nope=1 2>/dev/null"
check "edit docker -> ENOTSUP" "$R edit images '$img' '$tag' summary=x 2>&1 | grep -q ENOTSUP"
check "drop the edited copy" "$R -q delete bookworm '$ename' '$ever.1'"
# package groups (1.5.0): config-only, meta groups rendered by the module
gnames=$($R -r list bookworm | awk -F'\t' 'NR>2{print $1}' | head -2 | tr '\n' ' ')
g1=$(echo $gnames | cut -d' ' -f1)
check "group-set meta kit ($gnames)" "$R -q group-set bookworm kit type=meta 'name=Kit' 'packages=$gnames'"
check "groups file is nginx-style config" "grep -q 'groups bookworm {' '$W/conf.d/bookworm.groups.conf' && grep -q 'type meta;' '$W/conf.d/bookworm.groups.conf'"
check "deb meta-package rendered" "ls '$W/root/deb/groups/kit/' | grep -q '^kit_1_all.deb\$' && grep -q '^Package: kit\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "groups listing" "$R -r groups bookworm | awk -F'\t' '\$1==\"kit\" && \$2==\"meta\" && \$5==2 && \$6==2' | grep -q ."
check "group-set add bumps the meta version" "$R -q group-set bookworm kit 'add=no-such-pkg' && $R -r groups bookworm | awk -F'\t' '\$1==\"kit\"{exit !(\$4==2 && \$8==\"no-such-pkg\")}'"
check "meta-package v2 replaces v1" "[ -e '$W/root/deb/groups/kit/kit_2_all.deb' ] && [ ! -e '$W/root/deb/groups/kit/kit_1_all.deb' ]"
check "semantic group: no artifacts" "$R -q group-set bookworm team-a type=semantic 'packages=$g1' && [ ! -e '$W/root/deb/groups/team-a' ]"
check "list --group filters names" "[ \"\$($R -r list bookworm --group team-a | grep -vc '^[#O]')\" -eq 1 ]"
check "names show group membership" "$R -r list bookworm | awk -F'\t' -v n='$g1' '\$1==n' | grep -q 'kit team-a'"
check "repos counts groups" "[ \"\$($R -r repos | awk -F'\t' '\$1==\"bookworm\"{print \$7}')\" -eq 2 ]"
check "bad group id rejected" "! $R group-set bookworm 'Bad Id' type=meta 2>/dev/null"
check "group-delete kit" "$R -q group-delete bookworm kit && [ ! -e '$W/root/deb/groups/kit' ] && ! grep -q '^Package: kit\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "inline groups are read-only" "printf 'repository ro { format deb; group fixed { packages x; } }\\n' > '$W/conf.d/ro.conf' && $R -q reload && $R group-set ro fixed add=y 2>/dev/null; rc=\$?; rm -f '$W/conf.d/ro.conf'; $R -q reload; [ \$rc -ne 0 ]"
# disk usage (1.6.0)
check "usage reports free space and per-repo bytes" "$R -r usage | head -1 | grep -Eq '^OK used=[1-9][0-9]* size=[1-9][0-9]* free=[0-9]+ avail=[0-9]+' && $R -r usage bookworm | awk -F'\t' 'NR==3 && \$1==\"bookworm\" && \$4>0 && \$5>0' | grep -q ."
check "usage of unknown repo -> ENOENT" "$R usage nope 2>/dev/null; [ \$? -eq 4 ]"
check "repo-delete purge" "$R -q repo-delete extra purge && [ ! -e '$W/conf.d/extra.conf' ] && [ ! -e '$W/root/repos/extra' ]"

# restart: everything must be re-derived from the rendered metadata only
before=$(find "$W/root" -path '*/pool' -prune -o -type f -printf '%p %T@\n' | sort | md5sum)
kill $DPID; wait $DPID 2>/dev/null
"$B/src/repoctld/repoctld" -c "$W/repoctld.conf" > "$W/daemon2.log" 2>&1 &
DPID=$!
for i in $(seq 100); do [ -S "$W/repoctld.sock" ] && $R ping >/dev/null 2>&1 && break; sleep 0.1; done
for i in $(seq 100); do $R -r status | grep -q '^state.running' && break; sleep 0.1; done
check "state survives restart (no state files)" "[ \"\$($R -r repos | awk -F'\t' '\$1==\"arch\"{print \$4}')\" -ge 1 ]"
check "restart re-derives records from metadata (0 parsed)" "grep -q 'loaded (start_from auto)' '$W/daemon2.log' && ! grep 'loaded (' '$W/daemon2.log' | grep -v ' 0 parsed' | grep -v images"
check "restart renders nothing (metadata untouched)" "[ \"\$(find '$W/root' -path '*/pool' -prune -o -type f -printf '%p %T@\\n' | sort | md5sum)\" = '$before' ]"
check "packages listed after restart" "[ \"\$($R -r list bookworm | grep -vc '^[#O]')\" -eq $names ]"
check "show after restart reads the file" "$R show bookworm '$name' | grep -q '^files'"
check "semantic group survives restart (config only)" "$R -r groups bookworm | grep -q '^team-a'"
check "no state files in root" "[ -z \"\$(find '$W/root' -name '*.state' -o -name '*.db.json' -o -name '*.sqlite')\" ]"
kill $DPID; wait $DPID 2>/dev/null

# start_from metadata: no package file is parsed on start; a file the metadata
# does not describe is listed from its path and parsed by the next render
mkdir -p "$W/stage-manual/usr/share/manualpkg" "$W/root/deb/pool/manualpkg/1.0"
echo manual > "$W/stage-manual/usr/share/manualpkg/README"
$R build deb "$W/stage-manual" -o "$W/root/deb/pool/manualpkg/1.0/manualpkg_1.0_amd64.deb" --name manualpkg --version 1.0 --arch amd64 --summary "dropped by hand" >/dev/null
sed -i 's/^daemon {$/daemon {\n    start_from metadata;/' "$W/repoctld.conf"
check "config accepts start_from" "'$B/src/repoctld/repoctld' -t -c '$W/repoctld.conf' >/dev/null 2>&1"
check "config rejects a bad start_from" "sed 's/start_from metadata/start_from nope/' '$W/repoctld.conf' > '$W/bad.conf' && ! '$B/src/repoctld/repoctld' -t -c '$W/bad.conf' >/dev/null 2>&1"
"$B/src/repoctld/repoctld" -c "$W/repoctld.conf" > "$W/daemon3.log" 2>&1 &
DPID=$!
for i in $(seq 100); do [ -S "$W/repoctld.sock" ] && $R ping >/dev/null 2>&1 && break; sleep 0.1; done
for i in $(seq 100); do $R -r status | grep -q '^state.running' && break; sleep 0.1; done
check "start_from metadata parses nothing" "grep 'bookworm: loaded (start_from metadata)' '$W/daemon3.log' | grep -q ' 0 parsed, 1 unparsed (1 enabled), 0 stale'"
check "repo reports the start mode and unparsed files" "$R -r repo bookworm | grep -q '^loaded_mode.metadata' && $R -r repo bookworm | grep -q '^unparsed.1\$'"
check "unparsed file listed from its path" "$R -r list bookworm manualpkg | grep -q '^manualpkg.1.0'"
check "not rendered before the next render" "! grep -q '^Package: manualpkg\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "show parses the unparsed file" "$R show bookworm manualpkg 1.0 | grep -q 'dropped by hand'"
check "render parses it and publishes it" "$R -q render bookworm && grep -q '^Package: manualpkg\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages' && $R -r repo bookworm | grep -q '^unparsed.0\$'"
check "load <repo> pool re-parses every file" "$R -r load bookworm pool | grep -q '^OK loaded 1' && $R -r repo bookworm | grep -q '^loaded_mode.pool' && ! $R -r repo bookworm | grep -q '^loaded_parsed.0\$' && grep -q '^Package: manualpkg\$' '$W/root/deb/dists/bookworm/main/binary-amd64/Packages'"
check "load with a bad mode -> EINVAL" "$R load bookworm nope 2>&1 | grep -q EINVAL"
check "load * (all repositories)" "$R -r load | grep -q '^OK loaded [1-9]'"
check "per-repository start_from (not an attribute)" "printf 'repository ov { format deb; path ov; start_from pool; }\n' > '$W/conf.d/ov.conf' && $R -q reload && $R -r repo ov | grep -q '^start_from.pool' && ! $R -r repo ov | grep -q 'attr.start_from'; rc=\$?; rm -f '$W/conf.d/ov.conf'; $R -q reload; [ \$rc -eq 0 ]"
check "disabled versions are not parsed on start" "$R -q disable bookworm manualpkg 1.0 && $R -q load bookworm auto && $R -r repo bookworm | grep -q '^unparsed.1\$' && $R -r list bookworm manualpkg | grep -q disabled"
kill $DPID; wait $DPID 2>/dev/null
check "daemon down: metadata still on disk" "[ -s '$W/root/deb/dists/bookworm/Release' ]"

if [ $fail -eq 0 ]; then echo "ALL E2E TESTS PASSED"; else echo "E2E TESTS FAILED (see $W/daemon.log)"; fi
exit $fail
