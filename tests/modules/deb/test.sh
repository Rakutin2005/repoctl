#!/bin/sh
# Integration test of the deb module against real Debian tooling.
#
#   tests/modules/deb/test.sh <build-dir-of-src/modules/deb> [work-dir]
#
# Requires: dpkg-deb, apt-ftparchive, apt-get, python3, gcc.
set -eu

BUILD=$(cd "$1" && pwd)
WORK=${2:-$(mktemp -d)}
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../../src" && pwd)
MOD="$BUILD/libdeb.so"
DRV="$WORK/deb_driver"
fail() { echo "FAIL: $*"; exit 1; }
pass() { echo "PASS: $*"; }

rm -rf "$WORK/pkgs" "$WORK/repo" "$WORK/apt"
mkdir -p "$WORK/pkgs" "$WORK/repo"

gcc -std=c17 -Wall -Wextra -o "$DRV" "$HERE/deb_driver.c" \
    -I"$SRC/packlib/include" -I"$SRC/repolib/include" \
    -L"$BUILD/packlib" -L"$BUILD/repolib" -lrepolib -lpacklib \
    -Wl,-rpath,"$BUILD/packlib:$BUILD/repolib"

# ---------------------------------------------------------------- packages
mk() { # name version arch control-extra
    d="$WORK/pkgs/$1-$2-$3"
    mkdir -p "$d/DEBIAN" "$d/usr/share/doc/$1" "$d/usr/bin"
    echo "$1 $2" > "$d/usr/share/doc/$1/README"
    printf '#!/bin/sh\necho %s\n' "$1" > "$d/usr/bin/$1"
    chmod 755 "$d/usr/bin/$1"
    ln -sf "$1" "$d/usr/bin/$1-link"
    {
        echo "Package: $1"
        echo "Version: $2"
        echo "Architecture: $3"
        echo "Maintainer: Test <test@example.invalid>"
        echo "Section: misc"
        echo "Priority: optional"
        printf '%s\n' "$4"
        echo "Description: $1 test package"
        echo " Long description of $1."
        echo " ."
        echo " Second paragraph."
    } > "$d/DEBIAN/control"
    dpkg-deb --root-owner-group -Zxz --build "$d" "$WORK/pkgs/${1}_$(echo "$2" | sed 's/^[0-9]*://')_$3.deb" >/dev/null
}
mk libalpha 1.2-1 amd64 'Provides: alpha-virtual (= 1.2)
Depends: libc6 (>= 2.17)'
mk beta 2:3.0~rc1-2 amd64 'Pre-Depends: dpkg (>= 1.15)
Depends: libalpha (>= 1.0) | alpha-virtual, gamma:any (<< 9)
Recommends: gamma
Conflicts: oldbeta (<= 1.0)
Breaks: brokenbeta
Replaces: oldbeta'
mk gamma 0.9 all 'Suggests: beta
Enhances: libalpha'

# ---------------------------------------------------------------- inspect
for f in "$WORK"/pkgs/*.deb; do
    out=$("$DRV" "$MOD" inspect "$f") || fail "inspect $f"
    n=$(echo "$out" | sed -n 's/^name=//p')
    want=$(dpkg-deb -f "$f" Package)
    [ "$n" = "$want" ] || fail "name $n != $want"
    v=$(dpkg-deb -f "$f" Version)
    evr=$(echo "$out" | sed -n 's/^attr canonical.filename=//p')
    [ "$evr" = "$(basename "$f")" ] || fail "canonical $evr != $(basename "$f")"
    sha=$(echo "$out" | sed -n 's/^attr file.sha256=//p')
    [ "$sha" = "$(sha256sum "$f" | cut -d' ' -f1)" ] || fail "sha256 $f"
    files=$(echo "$out" | sed -n 's/^files=//p')
    want_files=$(dpkg-deb -c "$f" | awk '$6 != "./"' | wc -l)
    [ "$files" -ge "$want_files" ] || fail "file count $files < $want_files ($f)"
    "$DRV" "$MOD" roundtrip "$f" | grep -q "roundtrip OK" || fail "roundtrip $f"
    echo "  $n $v ok"
done
out=$("$DRV" "$MOD" inspect "$WORK"/pkgs/beta_*.deb)
echo "$out" | grep -q '^epoch=2$' || fail "epoch"
echo "$out" | grep -q '^version=3.0~rc1$' || fail "upstream version"
echo "$out" | grep -q '^release=2$' || fail "revision"
echo "$out" | grep -q '^rel requires dpkg \[>= 1.15\] pre$' || fail "pre-depends"
echo "$out" | grep -q '^rel requires libalpha \[>= 1.0\]$' || fail "depends"
echo "$out" | grep -q '^rel requires alpha-virtual \[\] alt$' || fail "alternative"
echo "$out" | grep -q '^rel requires gamma \[< 9\]$' || fail "<< mapping / arch qualifier"
echo "$out" | grep -q '^rel conflicts oldbeta \[<= 1.0\]$' || fail "conflicts"
echo "$out" | grep -q '^rel breaks brokenbeta' || fail "breaks"
echo "$out" | grep -q '^rel recommends gamma' || fail "recommends"
"$DRV" "$MOD" inspect "$WORK"/pkgs/libalpha_*.deb | grep -q '^rel provides alpha-virtual \[= 1.2\]$' || fail "provides"
"$DRV" "$MOD" inspect /etc/hostname >/dev/null 2>&1 && fail "garbage accepted"
pass "inspect / roundtrip / relations"

# ---------------------------------------------------------------- build
"$DRV" "$MOD" build "$WORK/pkgs/built.deb" | grep -q "rc=0" || fail "build"
dpkg-deb -I "$WORK/pkgs/built.deb" >/dev/null || fail "dpkg-deb -I rejects built.deb"
[ "$(dpkg-deb -f "$WORK/pkgs/built.deb" Version)" = "1:2.0~rc1-3" ] || fail "built version"
dpkg-deb -f "$WORK/pkgs/built.deb" Depends | grep -q 'libc6 (>= 2.17), bash | dash' || fail "built depends"
dpkg-deb -c "$WORK/pkgs/built.deb" | grep -q './usr/bin/repoctl-built' || fail "built content"
dpkg-deb -c "$WORK/pkgs/built.deb" | grep -q 'rb -> repoctl-built' || fail "built symlink"
mkdir -p "$WORK/x" && dpkg-deb -x "$WORK/pkgs/built.deb" "$WORK/x"
[ "$(sh "$WORK/x/usr/bin/repoctl-built")" = "built-by-repoctl" ] || fail "built payload"
"$DRV" "$MOD" inspect "$WORK/pkgs/built.deb" | grep -q '^name=repoctl-built$' || fail "reparse built"
pass "build .deb from model (dpkg-deb accepts it)"

# ---------------------------------------------------------------- render
for f in "$WORK"/pkgs/*.deb; do
    n=$(dpkg-deb -f "$f" Package); v=$(dpkg-deb -f "$f" Version)
    mkdir -p "$WORK/repo/pool/$n/$v"
    cp "$f" "$WORK/repo/pool/$n/$v/"
done
# a disabled package and a foreign file must not be indexed
mkdir -p "$WORK/repo/pool/libalpha/0.1-1.disabled"
cp "$WORK"/pkgs/libalpha_*.deb "$WORK/repo/pool/libalpha/0.1-1.disabled/"
echo junk > "$WORK/repo/pool/gamma/0.9/notes.txt"
# stale file in dists/ must be pruned
mkdir -p "$WORK/repo/dists/bookworm/main/binary-i386" && echo x > "$WORK/repo/dists/bookworm/main/binary-i386/Packages"

"$DRV" "$MOD" render "$WORK/repo" distribution=bookworm component=main \
    origin=repoctl label=repoctl-test "architectures=amd64 arm64" > "$WORK/render.out" || { cat "$WORK/render.out"; fail render; }
grep -q "packages: 4" "$WORK/render.out" || { cat "$WORK/render.out"; fail "package count"; }
grep -q "beta -> libalpha" "$WORK/render.out" || fail "graph edge beta -> libalpha"
D="$WORK/repo/dists/bookworm"
[ -f "$D/Release" ] && [ -f "$D/main/binary-amd64/Packages.gz" ] && [ -f "$D/main/binary-arm64/Packages" ] || fail "layout"
[ ! -e "$D/main/binary-i386/Packages" ] || fail "stale file not pruned"
[ "$(grep -c '^Package:' "$D/main/binary-amd64/Packages")" = 4 ] || fail "amd64 count"
[ "$(grep -c '^Package:' "$D/main/binary-arm64/Packages")" = 2 ] || fail "arm64 has only arch:all"
zcat "$D/main/binary-amd64/Packages.gz" | cmp - "$D/main/binary-amd64/Packages" || fail "gz mismatch"

python3 - "$WORK/repo" <<'EOF' || fail "Release checksums / Packages vs apt-ftparchive"
import hashlib, os, subprocess, sys
root = sys.argv[1]
d = os.path.join(root, "dists/bookworm")
rel = open(os.path.join(d, "Release")).read()
section = None
seen = 0
for line in rel.splitlines():
    if line.endswith(":") and not line.startswith(" "):
        section = line[:-1]; continue
    if line.startswith(" ") and section in ("MD5Sum", "SHA256"):
        h, size, name = line.split()
        data = open(os.path.join(d, name), "rb").read()
        algo = "md5" if section == "MD5Sum" else "sha256"
        assert hashlib.new(algo, data).hexdigest() == h, (name, algo)
        assert len(data) == int(size), name
        seen += 1
assert seen >= 12, seen
def parse(text):
    out = {}
    for para in text.strip().split("\n\n"):
        fields = {}
        key = None
        for l in para.splitlines():
            if l[:1] in (" ", "\t"):
                fields[key] += "\n" + l
            else:
                key, _, v = l.partition(":")
                fields[key] = v.strip()
        out[(fields["Package"], fields["Version"])] = fields
    return out
ours = parse(open(os.path.join(d, "main/binary-amd64/Packages")).read())
ref = parse(subprocess.run(["apt-ftparchive", "packages", "pool"], cwd=root,
                           capture_output=True, text=True, check=True).stdout)
ref = {k: v for k, v in ref.items() if not "disabled" in v["Filename"]}
assert set(ours) == set(ref), (set(ours), set(ref))
for k in ref:
    for f in ("Filename", "Size", "MD5sum", "SHA256", "Depends", "Pre-Depends",
              "Provides", "Architecture", "Installed-Size", "Description"):
        if f in ref[k]:
            assert ours[k].get(f) == ref[k][f], (k, f, ours[k].get(f), ref[k][f])
print("release+packages ok")
EOF
pass "render (Release digests, Packages == apt-ftparchive)"

# ---------------------------------------------------------------- index / incremental
ATTRS="distribution=bookworm component=main origin=repoctl label=repoctl-test"
ARCHES="architectures=amd64 arm64"
"$DRV" "$MOD" index "$WORK/repo" > "$WORK/index.out" || { cat "$WORK/index.out"; fail index; }
[ "$(grep -c '^pkg ' "$WORK/index.out")" = 4 ] || { cat "$WORK/index.out"; fail "index count"; }
python3 - "$WORK/repo" "$WORK/index.out" <<'PYEOF' || fail "index locations/sizes/segments"
import os, sys
root, out = sys.argv[1], sys.argv[2]
n = 0
for line in open(out):
    if not line.startswith("pkg "):
        continue
    line = line.rstrip("\n")
    head, seg = line.split(" seg=", 1)
    f = head.split(" ")
    name = f[1]
    kv = dict(x.split("=", 1) for x in f[3:])
    loc, size = kv["loc"], kv["size"]
    assert os.path.getsize(os.path.join(root, loc)) == int(size), (loc, size)
    segs = seg.split(";")
    want = 2 if name in ("gamma", "repoctl-built") else 1  # Architecture: all
    assert len(segs) == want, (name, segs)
    for s in segs:
        part, off, ln = s.split(" ")
        data = open(os.path.join(root, part), "rb").read()[int(off):int(off) + int(ln)]
        assert data.startswith(b"Package: " + name.encode() + b"\n"), (name, data[:40])
        assert (b"\nFilename: " + loc.encode() + b"\n") in data, (name, part)
        assert data.endswith(b"\n\n"), (name, data[-5:])
    n += 1
assert n == 4, n
print("index ok")
PYEOF
grep -q '^pkg beta 2:3.0~rc1-2 .*deps=[1-9]' "$WORK/index.out" || fail "index relations/version"
pass "index from rendered metadata (locations, sizes, beacons)"

rm -rf "$WORK/dists.full"; cp -a "$WORK/repo/dists" "$WORK/dists.full"
out=$("$DRV" "$MOD" sync "$WORK/repo" $ATTRS "$ARCHES") || { echo "$out"; fail "sync"; }
echo "$out" | grep -q 'files=5 indexed=4 parsed=0 stale=0 invalid=1 has_index=1 changed=0 written=0' || { echo "$out"; fail "unchanged sync must reuse everything and write nothing"; }
diff -r "$WORK/dists.full" "$WORK/repo/dists" >/dev/null || fail "unchanged incremental render differs"
pass "unchanged repo: everything from index, byte-identical, 0 files written"

# add a package: incremental (repo) vs full (repoB)
d="$WORK/pkgs/delta"; mkdir -p "$d/DEBIAN" "$d/usr/share/doc/delta"
echo delta > "$d/usr/share/doc/delta/README"
printf 'Package: delta\nVersion: 1.0-1\nArchitecture: amd64\nMaintainer: T <t@example.invalid>\nDepends: beta\nDescription: delta pkg\n long\n' > "$d/DEBIAN/control"
dpkg-deb --root-owner-group --build "$d" "$WORK/pkgs/delta_1.0-1_amd64.deb" >/dev/null
rm -rf "$d"
mkdir -p "$WORK/repo/pool/delta/1.0-1" && cp -a "$WORK/pkgs/delta_1.0-1_amd64.deb" "$WORK/repo/pool/delta/1.0-1/"
rm -rf "$WORK/repoB"; cp -a "$WORK/repo" "$WORK/repoB"
# unchanged packages must come from the metadata: make their files unreadable
[ "$(id -u)" = 0 ] || chmod 000 "$WORK"/repo/pool/beta/*/*.deb "$WORK"/repo/pool/libalpha/1.2-1/*.deb
out=$("$DRV" "$MOD" sync "$WORK/repo" $ATTRS "$ARCHES") || { echo "$out"; fail "sync add"; }
chmod 644 "$WORK"/repo/pool/beta/*/*.deb "$WORK"/repo/pool/libalpha/1.2-1/*.deb
echo "$out" | grep -q 'files=6 indexed=4 parsed=1 stale=0' || { echo "$out"; fail "add: stats"; }
"$DRV" "$MOD" sync "$WORK/repoB" full $ATTRS "$ARCHES" | grep -q 'parsed=5 stale=0 invalid=1' || fail "full sync"
diff -r "$WORK/repo/dists" "$WORK/repoB/dists" || fail "incremental != full after adding a package"
pass "added package: incremental render == full render"

# remove it again: stale index entry
rm -rf "$WORK/repo/pool/delta" "$WORK/repoB/pool/delta"
out=$("$DRV" "$MOD" sync "$WORK/repo" $ATTRS "$ARCHES")
echo "$out" | grep -q 'indexed=4 parsed=0 stale=1 .*changed=1' || { echo "$out"; fail "remove: stats"; }
"$DRV" "$MOD" sync "$WORK/repoB" full $ATTRS "$ARCHES" >/dev/null || fail "full sync 2"
diff -r "$WORK/repo/dists" "$WORK/repoB/dists" || fail "incremental != full after removal"
diff -r "$WORK/repo/dists" "$WORK/dists.full" >/dev/null || fail "removal does not restore the original metadata"
pass "removed package: incremental render == full render"

# tampered old Packages: beacons fail, packages are re-read from the pool
sed -i '1s/^/X/' "$WORK/repo/dists/bookworm/main/binary-amd64/Packages"
out=$("$DRV" "$MOD" sync "$WORK/repo" $ATTRS "$ARCHES") || { echo "$out"; fail "sync tampered"; }
echo "$out" | grep -q 'written=[1-9]' || { echo "$out"; fail "tampered Packages not rewritten"; }
diff -r "$WORK/repo/dists" "$WORK/repoB/dists" || fail "fallback after tampering differs from full render"
find "$WORK/repo" -name '*.rndr-progress' | grep -q . && fail "leftover .rndr-progress"
pass "tampered index: beacon check falls back to the package files, output identical"

# ---------------------------------------------------------------- mload
"$DRV" "$MOD" mload "$D/main/binary-amd64/Packages.gz" > "$WORK/mload.out" || fail mload
[ "$(grep -c 'pool/' "$WORK/mload.out")" = 4 ] || { cat "$WORK/mload.out"; fail "mload count"; }
pass "mload Packages.gz"

# ---------------------------------------------------------------- apt
A="$WORK/apt"
mkdir -p "$A/state/lists/partial" "$A/cache/archives/partial" "$A/etc/apt.conf.d" "$A/etc/preferences.d" "$A/dl"
: > "$A/state/status"
echo "deb [trusted=yes arch=amd64] file://$WORK/repo bookworm main" > "$A/sources.list"
APT="-o Dir::State=$A/state -o Dir::State::status=$A/state/status -o Dir::Cache=$A/cache
     -o Dir::Etc::sourcelist=$A/sources.list -o Dir::Etc::sourceparts=/nonexistent
     -o Dir::Etc::Parts=$A/etc/apt.conf.d -o Dir::Etc::preferencesparts=$A/etc/preferences.d
     -o APT::Architecture=amd64 -o Debug::NoLocking=1 -o APT::Sandbox::User=$(id -un)"
# shellcheck disable=SC2086
apt-get $APT update > "$A/update.log" 2>&1 || { cat "$A/update.log"; fail "apt-get update"; }
grep -qiE "^(W|E):" "$A/update.log" && { cat "$A/update.log"; fail "apt-get update warnings"; }
# shellcheck disable=SC2086
apt-cache $APT show beta | grep -q '^Version: 2:3.0~rc1-2' || fail "apt-cache show beta"
# shellcheck disable=SC2086
apt-cache $APT policy gamma | grep -q 'Candidate: 0.9' || fail "apt-cache policy gamma"
# shellcheck disable=SC2086
(cd "$A/dl" && apt-get $APT download beta libalpha gamma) > "$A/dl.log" 2>&1 || { cat "$A/dl.log"; fail "apt-get download"; }
POOL_SUMS=$(find "$WORK/repo/pool" -name '*.deb' -exec sha256sum {} + | cut -d' ' -f1)
for f in "$A"/dl/*.deb; do
    echo "$POOL_SUMS" | grep -qx "$(sha256sum "$f" | cut -d' ' -f1)" || fail "downloaded $f differs from pool"
done
[ "$(ls "$A"/dl/*.deb | wc -l)" = 3 ] || fail "download count"
pass "apt-get update / show / policy / download against rendered repo"

# ---------------------------------------------------------------- meta groups
G="$WORK/repoG"; rm -rf "$G"; cp -a "$WORK/repo" "$G"
gsync() { # [full]: render $G with the meta groups
    # shellcheck disable=SC2086
    "$DRV" "$MOD" sync "$G" $1 $ATTRS "$ARCHES" "groups=kit full beta" "group.kit.name=Kit" \
        "group.kit.description=Alpha and gamma" "group.kit.version=2.0" \
        "group.kit.packages=libalpha gamma nope" "group.full.packages=beta"
}
gsync full >/dev/null || fail "groups render"
KIT="$G/groups/kit/kit_2.0_all.deb"
[ -f "$KIT" ] && [ -f "$G/groups/full/full_1_all.deb" ] || fail "meta-packages missing"
[ ! -e "$G/groups/beta" ] || fail "meta-package shadows the real package beta"
[ "$(dpkg-deb -f "$KIT" Depends)" = "libalpha, gamma" ] || fail "kit Depends: $(dpkg-deb -f "$KIT" Depends)"
[ "$(dpkg-deb -f "$KIT" Architecture)" = all ] && [ "$(dpkg-deb -f "$KIT" Section)" = metapackages ] \
    || fail "kit control"
dpkg-deb -f "$KIT" Description | head -1 | grep -qx Kit || fail "kit description"
for a in amd64 arm64; do
    grep -q '^Filename: groups/kit/kit_2.0_all.deb$' "$G/dists/bookworm/main/binary-$a/Packages" || fail "kit not in $a Packages"
done
python3 - "$G" <<'PYEOF' || fail "meta stanza checksums"
import hashlib, os, sys
root = sys.argv[1]
text = open(os.path.join(root, "dists/bookworm/main/binary-amd64/Packages")).read()
for st in text.split("\n\n"):
    f = dict(l.split(": ", 1) for l in st.splitlines() if ": " in l and not l.startswith(" "))
    if f.get("Filename", "").startswith("groups/"):
        data = open(os.path.join(root, f["Filename"]), "rb").read()
        assert int(f["Size"]) == len(data)
        assert f["SHA256"] == hashlib.sha256(data).hexdigest()
        assert f["MD5sum"] == hashlib.md5(data).hexdigest()
PYEOF
sha=$(sha256sum "$KIT")
gsync "" | grep -q 'stale=0 .*written=0' || fail "unchanged groups: render must be identical"
[ "$sha" = "$(sha256sum "$KIT")" ] || fail "meta-package not deterministic"
"$DRV" "$MOD" index "$G" | grep -q '^pkg \(kit\|full\) ' && fail "meta-package indexed as a pool record"
# shellcheck disable=SC2086
"$DRV" "$MOD" sync "$G" $ATTRS "$ARCHES" | grep -q 'stale=0' || fail "render without groups"
[ -z "$(find "$G/groups" -mindepth 1 2>/dev/null)" ] || fail "groups/ not pruned"
diff -r "$G/dists" "$WORK/repo/dists" >/dev/null || fail "groups removed: metadata differs from a repository without groups"
gsync full >/dev/null
GA="$WORK/aptg"
mkdir -p "$GA/state/lists/partial" "$GA/cache/archives/partial"
echo "deb [trusted=yes arch=amd64] file://$G bookworm main" > "$GA/sources.list"
GAPT="-o Dir::State=$GA/state -o Dir::State::status=$A/state/status -o Dir::Cache=$GA/cache
     -o Dir::Etc::sourcelist=$GA/sources.list -o Dir::Etc::sourceparts=/nonexistent
     -o Dir::Etc::Parts=$A/etc/apt.conf.d -o Dir::Etc::preferencesparts=$A/etc/preferences.d
     -o APT::Architecture=amd64 -o Debug::NoLocking=1 -o APT::Sandbox::User=$(id -un)"
# shellcheck disable=SC2086
apt-get $GAPT update > "$GA/update.log" 2>&1 || { cat "$GA/update.log"; fail "apt-get update (groups)"; }
# shellcheck disable=SC2086
apt-cache $GAPT depends kit > "$GA/deps.log" 2>&1 || { cat "$GA/deps.log"; fail "apt-cache depends kit"; }
grep -q 'Depends: libalpha$' "$GA/deps.log" && grep -q 'Depends: gamma$' "$GA/deps.log" \
    || { cat "$GA/deps.log"; fail "apt-cache depends kit"; }
pass "meta groups: groups/<id>/<id>_<ver>_all.deb, deterministic, indexed out, removable, apt resolves"
if command -v docker >/dev/null 2>&1 && docker image inspect debian:bookworm >/dev/null 2>&1; then
    out=$(docker run --rm -v "$G:/repo:ro" debian:bookworm sh -c \
        'echo "deb [trusted=yes] file:///repo bookworm main" > /etc/apt/sources.list.d/t.list &&
         apt-get -o Dir::Etc::sourcelist=/dev/null update >/dev/null 2>&1 &&
         DEBIAN_FRONTEND=noninteractive apt-get -o Dir::Etc::sourcelist=/dev/null install -y kit >/dev/null 2>&1 &&
         dpkg-query -W -f "\${Package} \${Status}\n" kit libalpha gamma' 2>&1) \
        || { echo "$out"; fail "apt-get install kit (debian:bookworm)"; }
    [ "$(echo "$out" | grep -c 'install ok installed')" = 3 ] || { echo "$out"; fail "kit members not installed"; }
    pass "apt-get install kit (debian:bookworm) installed the meta-package and its members"
else
    echo "skip - apt-get install kit in debian:bookworm (no docker image)"
fi

# ---------------------------------------------------------------- rewrite (editor)
RWD="$WORK/rewrite_driver"
gcc -std=c17 -Wall -Wextra -Werror -o "$RWD" "$HERE/../rewrite_driver.c" \
    -I"$SRC/packlib/include" -L"$BUILD/packlib" -lpacklib -Wl,-rpath,"$BUILD/packlib"
[ "$("$RWD" "$MOD" --has-symbol)" = yes ] || fail "packlib_package_rewrite not exported"
src=$(ls "$WORK"/pkgs/beta_*.deb)
dst="$WORK/beta_3.1-1_amd64.deb"
rm -f "$dst"
"$RWD" "$MOD" "$src" "$dst" "summary=beta edited" "description=Edited text.

Second paragraph." "version=2:3.1-1" "+requires=bash >= 5" "url=https://beta.invalid" \
    > "$WORK/rewrite.txt" || fail "rewrite beta"
[ "$(dpkg-deb -f "$dst" Version)" = "2:3.1-1" ] || fail "rewrite: version"
dpkg-deb -f "$dst" Description | head -1 | grep -qx "beta edited" || fail "rewrite: summary"
dpkg-deb -f "$dst" Description | grep -q "^ Edited text.$" || fail "rewrite: description"
dpkg-deb -f "$dst" Depends | grep -q "bash (>= 5)" || fail "rewrite: added depends"
[ "$(dpkg-deb -f "$dst" Pre-Depends)" = "$(dpkg-deb -f "$src" Pre-Depends)" ] || fail "rewrite: pre-depends"
for fld in Conflicts Breaks Replaces Recommends Maintainer Section Priority; do
    [ "$(dpkg-deb -f "$dst" $fld)" = "$(dpkg-deb -f "$src" $fld)" ] || fail "rewrite: $fld changed"
done
[ "$(dpkg-deb -f "$dst" Homepage)" = "https://beta.invalid" ] || fail "rewrite: homepage"
[ "$(dpkg-deb -c "$src")" = "$(dpkg-deb -c "$dst")" ] || fail "rewrite: file list changed"
rm -rf "$WORK/ar1" "$WORK/ar2"; mkdir -p "$WORK/ar1" "$WORK/ar2"
(cd "$WORK/ar1" && ar x "$src") && (cd "$WORK/ar2" && ar x "$dst")
cmp -s "$WORK"/ar1/data.tar.* "$WORK"/ar2/data.tar.* || fail "rewrite: data.tar not byte-identical"
[ "$(ar t "$dst" | tr '\n' ' ')" = "$(ar t "$src" | tr '\n' ' ')" ] || fail "rewrite: ar members"
"$RWD" "$MOD" "$src" "$src" "summary=x" >/dev/null 2>&1 && fail "rewrite: dst == src accepted"
ls "$WORK"/*.rndr-progress >/dev/null 2>&1 && fail "rewrite: leftover .rndr-progress"
pass "rewrite: control regenerated, data.tar byte-identical, dpkg-deb accepts it"

echo "ALL DEB TESTS PASSED"
