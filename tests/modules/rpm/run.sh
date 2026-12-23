#!/bin/bash
# Integration test of the rpm module against real rpmbuild output.
#
#   tests/modules/rpm/run.sh [work-dir]
#
# Needs: cmake, gcc, rpmbuild, rpm, rpm2cpio, cpio, python3.
# Optional: docker with a local or pullable fedora image (dnf validation).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../../src" && pwd)
WORK=${1:-$(mktemp -d)}
BUILD=${RPM_BUILD_DIR:-$WORK/build}
mkdir -p "$WORK"
fail() { echo "FAIL: $*" >&2; exit 1; }
ok() { echo "ok - $*"; }

# 1. build the module standalone + the driver
cmake -S "$SRC/modules/rpm" -B "$BUILD" >/dev/null
cmake --build "$BUILD" -j"$(nproc)" 2>&1 | { grep -E "warning|error" || true; }
MOD="$BUILD/librpm.so"
[ -f "$MOD" ] || fail "module not built"
gcc -std=c17 -Wall -Wextra -o "$WORK/rpm_driver" "$HERE/rpm_driver.c" \
    -I"$SRC/packlib/include" -I"$SRC/repolib/include" \
    -L"$BUILD/packlib" -L"$BUILD/repolib" -lrepolib -lpacklib \
    -Wl,-rpath,"$BUILD/packlib:$BUILD/repolib"
DRV="$WORK/rpm_driver"
ok "module and driver built"

# 2. real packages
TOP="$WORK/rpmtop"
rm -rf "$TOP"; mkdir -p "$TOP"
for spec in alpha beta; do
    rpmbuild -bb --quiet --define "_topdir $TOP" --define "debug_package %{nil}" \
        --define "__os_install_post %{nil}" "$HERE/specs/$spec.spec" >/dev/null 2>&1 \
        || fail "rpmbuild $spec"
done
rpmbuild -bb --quiet --target x86_64 --define "_topdir $TOP" --define "debug_package %{nil}" \
    --define "__os_install_post %{nil}" "$HERE/specs/gamma.spec" >/dev/null 2>&1 \
    || fail "rpmbuild gamma"
mapfile -t RPMS < <(find "$TOP/RPMS" -name '*.rpm' | sort)
[ "${#RPMS[@]}" -eq 3 ] || fail "expected 3 rpms, got ${#RPMS[@]}"
ok "rpmbuild produced ${#RPMS[@]} packages"

# 3. cross-check every package against rpm -qp
for f in "${RPMS[@]}"; do
    out=$("$DRV" info "$MOD" "$f") || fail "info $f"
    get() { printf '%s\n' "$out" | sed -n "s/^$1=//p" | head -1; }
    exp=$(rpm -qp --qf '%{NAME}|%|EPOCH?{%{EPOCH}}:{0}||%{VERSION}|%{RELEASE}|%{ARCH}|%{SUMMARY}|%{LICENSE}' "$f" 2>/dev/null)
    got="$(get name)|$(get epoch)|$(get version)|$(get release)|$(get arch)|$(get summary)|$(get license)"
    [ "$exp" = "$got" ] || fail "fields of $f: expected '$exp' got '$got'"
    exp=$(rpm -qp --qf '[%{REQUIRENAME}\n]' "$f" 2>/dev/null | sort)
    got=$(printf '%s\n' "$out" | sed -n 's/^requires=//p' | sed 's/ \[pre\]$//; s/ [<>=]\+ .*$//' | sort)
    [ "$exp" = "$got" ] || fail "requires of $f differ:\n$exp\n--\n$got"
    exp=$(rpm -qp --qf '[%{PROVIDENAME}\n]' "$f" 2>/dev/null | sort)
    got=$(printf '%s\n' "$out" | sed -n 's/^provides=//p' | sed 's/ [<>=]\+ .*$//' | sort)
    [ "$exp" = "$got" ] || fail "provides of $f differ"
    exp=$(rpm -qpl "$f" 2>/dev/null | sort)
    got=$(printf '%s\n' "$out" | sed -n 's/^file=//p' | sort)
    [ "$exp" = "$got" ] || fail "file list of $f differs:\n$exp\n--\n$got"
    exp=$(rpm -qp --qf '%{SIZE}' "$f" 2>/dev/null)
    [ "$exp" = "$(get attr.installed.size)" ] || fail "installed size of $f"
    exp=$(sha256sum "$f" | cut -d' ' -f1)
    [ "$exp" = "$(get attr.file.sha256)" ] || fail "sha256 of $f"
done
out=$("$DRV" info "$MOD" "$(printf '%s\n' "${RPMS[@]}" | grep /alpha-)")
printf '%s\n' "$out" | grep -qx 'requires=/bin/sh \[pre\]' || fail "pre flag missing"
printf '%s\n' "$out" | grep -qx 'conflicts=oldalpha < 1' || fail "conflicts"
printf '%s\n' "$out" | grep -qx 'obsoletes=alpha-legacy <= 0.5' || fail "obsoletes"
printf '%s\n' "$out" | grep -qx 'recommends=gamma' || fail "recommends"
printf '%s\n' "$out" | grep -qx 'suggests=delta' || fail "suggests"
printf '%s\n' "$out" | grep -qx 'attr.rpm.ghost=/var/log/alpha.log' || fail "ghost"
[ "$(printf '%s\n' "$out" | grep -c '^attr.rpm.changelog=')" = 2 ] || fail "changelog"
printf '%s\n' "$out" | grep -qx 'attr.canonical.filename=alpha-1.0-1.noarch.rpm' || fail "canonical"
ok "metadata matches rpm -qp for all packages"

# 4. storage layout + render
REPO="$WORK/repo"
rm -rf "$REPO"
for f in "${RPMS[@]}"; do
    n=$(rpm -qp --qf '%{NAME}' "$f" 2>/dev/null)
    v=$(rpm -qp --qf '%|EPOCH?{%{EPOCH}:}:{}|%{VERSION}-%{RELEASE}' "$f" 2>/dev/null)
    mkdir -p "$REPO/pool/$n/$v"
    cp "$f" "$REPO/pool/$n/$v/"
done
mkdir -p "$REPO/pool/beta/0.0-1.disabled"
cp "$(printf '%s\n' "${RPMS[@]}" | grep /beta-)" "$REPO/pool/beta/0.0-1.disabled/old.rpm"
echo "not an rpm" > "$REPO/pool/beta/0.9.5-2/README.txt"
"$DRV" render "$MOD" "$REPO" | grep -q 'render rc=0' || fail "render"
python3 - "$REPO" <<'PY' || fail "repodata validation"
import gzip, hashlib, os, sys, xml.etree.ElementTree as ET
repo = sys.argv[1]
ns = {"r": "http://linux.duke.edu/metadata/repo", "c": "http://linux.duke.edu/metadata/common",
      "rpm": "http://linux.duke.edu/metadata/rpm"}
md = ET.parse(os.path.join(repo, "repodata/repomd.xml")).getroot()
types = {}
for d in md.findall("r:data", ns):
    href = d.find("r:location", ns).get("href")
    raw = open(os.path.join(repo, href), "rb").read()
    plain = gzip.decompress(raw)
    assert hashlib.sha256(raw).hexdigest() == d.find("r:checksum", ns).text, href
    assert hashlib.sha256(plain).hexdigest() == d.find("r:open-checksum", ns).text, href
    assert int(d.find("r:size", ns).text) == len(raw)
    assert int(d.find("r:open-size", ns).text) == len(plain)
    types[d.get("type")] = ET.fromstring(plain)
assert set(types) == {"primary", "filelists", "other"}, types
prim = types["primary"]
pkgs = prim.findall("c:package", ns)
assert prim.get("packages") == "3" and len(pkgs) == 3, len(pkgs)
names = sorted(p.find("c:name", ns).text for p in pkgs)
assert names == ["alpha", "beta", "gamma"], names
for p in pkgs:
    loc = p.find("c:location", ns).get("href")
    data = open(os.path.join(repo, loc), "rb").read()
    assert hashlib.sha256(data).hexdigest() == p.find("c:checksum", ns).text
    assert int(p.find("c:size", ns).get("package")) == len(data)
    fmt = p.find("c:format", ns)
    hr = fmt.find("rpm:header-range", ns)
    assert int(hr.get("start")) < int(hr.get("end")) <= len(data)
    if p.find("c:name", ns).text == "alpha":
        v = p.find("c:version", ns)
        assert (v.get("epoch"), v.get("ver"), v.get("rel")) == ("2", "1.0", "1")
        req = {e.get("name"): e.attrib for e in fmt.find("rpm:requires", ns)}
        assert req["beta"]["flags"] == "GE" and req["beta"]["ver"] == "0.9", req
        assert req["/bin/sh"].get("pre") == "1", req
        assert not any(n.startswith("rpmlib(") for n in req)
        files = [f.text for f in fmt.findall("c:file", ns)]
        assert "/usr/bin/alpha" in files and "/etc/alpha.conf" in files, files
        assert "/usr/share/doc/alpha/README" not in files
        assert fmt.find("rpm:recommends", ns) is not None
fl = types["filelists"].findall("{http://linux.duke.edu/metadata/filelists}package")
alpha = [p for p in fl if p.get("name") == "alpha"][0]
ftypes = {f.text: f.get("type") for f in alpha.findall("{http://linux.duke.edu/metadata/filelists}file")}
assert ftypes["/var/lib/alpha"] == "dir" and ftypes["/var/log/alpha.log"] == "ghost", ftypes
assert "/usr" not in ftypes
oth = types["other"].findall("{http://linux.duke.edu/metadata/other}package")
alpha = [p for p in oth if p.get("name") == "alpha"][0]
assert len(alpha.findall("{http://linux.duke.edu/metadata/other}changelog")) == 2
print("repodata ok")
PY
ok "repodata rendered and validated (checksums, sizes, entries, file types)"

# 5. idempotent re-render: nothing rewritten, no stale files
before=$(cd "$REPO/repodata" && ls -l --time-style=+%s.%N | sha256sum)
"$DRV" render "$MOD" "$REPO" >/dev/null
after=$(cd "$REPO/repodata" && ls -l --time-style=+%s.%N | sha256sum)
[ "$before" = "$after" ] || fail "re-render changed repodata"
touch "$REPO/repodata/stale.xml.gz"
"$DRV" render "$MOD" "$REPO" >/dev/null
[ ! -e "$REPO/repodata/stale.xml.gz" ] || fail "stale file not pruned"
[ "$(ls "$REPO/repodata" | wc -l)" = 4 ] || fail "unexpected repodata files"
ok "re-render is idempotent and prunes stale files"

# 5b. incremental metadata: index (beacons) + segment reuse
out=$("$DRV" index "$MOD" "$REPO") || fail "index"
[ "$(printf '%s\n' "$out" | wc -l)" = 3 ] || { echo "$out"; fail "index: expected 3 packages"; }
printf '%s\n' "$out" | python3 -c '
import gzip, os, sys
repo = sys.argv[1]
parts = {}
for line in sys.stdin:
    name, loc, size, segs = line.rstrip("\n").split("\t")
    assert os.path.getsize(os.path.join(repo, loc)) == int(size), (loc, size)
    segs = [s.split(" ") for s in segs.split(";")]
    assert len(segs) == 3, segs
    kinds = set()
    for part, off, ln in segs:
        if part not in parts:
            parts[part] = gzip.decompress(open(os.path.join(repo, part), "rb").read())
        frag = parts[part][int(off):int(off) + int(ln)]
        assert frag.startswith(b"<package ") and frag.endswith(b"</package>\n"), frag[:80]
        assert (b"name=\"%s\"" % name.encode()) in frag or (b"<name>%s</name>" % name.encode()) in frag
        if part.endswith("-primary.xml.gz"):
            assert ("<location href=\"%s\"/>" % loc).encode() in frag
        kinds.add(part.rsplit("-", 1)[1])
    assert kinds == {"primary.xml.gz", "filelists.xml.gz", "other.xml.gz"}, kinds
print("beacons ok")
' "$REPO" >/dev/null || fail "index beacons do not address the package fragments"
mkdir -p "$WORK/empty"
out=$("$DRV" index "$MOD" "$WORK/empty" || true)
[ "$out" = "index rc=-3" ] || fail "index without repodata must be NOT_FOUND"
ok "index: every package with location, size and 3 verified beacons (no package file read)"

before=$(cd "$REPO/repodata" && ls -l --time-style=+%s.%N | sha256sum)
out=$("$DRV" sync "$MOD" "$REPO")
[ "$out" = "sync files=4 indexed=3 parsed=0 stale=0 invalid=1 has_index=1 changed=0 written=0 rc=0" ] \
    || fail "unchanged sync: $out"
after=$(cd "$REPO/repodata" && ls -l --time-style=+%s.%N | sha256sum)
[ "$before" = "$after" ] || fail "unchanged incremental render rewrote repodata"
ok "unchanged repository: register rebuilt from metadata, nothing parsed, 0 files written"

cat > "$WORK/delta.spec" <<'SPEC'
Name:           delta
Version:        3.1
Release:        1
Summary:        Delta tool
License:        MIT
BuildArch:      noarch
Requires:       libbeta >= 0.9
%description
Delta.
%changelog
* Mon Jan 05 2026 Tester <t@example.com> - 3.1-1
- first
%install
mkdir -p %{buildroot}/usr/bin
printf '#!/bin/sh\necho delta\n' > %{buildroot}/usr/bin/delta
chmod 755 %{buildroot}/usr/bin/delta
%files
/usr/bin/delta
SPEC
rpmbuild -bb --quiet --define "_topdir $TOP" --define "debug_package %{nil}" \
    --define "__os_install_post %{nil}" "$WORK/delta.spec" >/dev/null 2>&1 || fail "rpmbuild delta"
DELTA=$(find "$TOP/RPMS" -name 'delta-*.rpm')
INC="$WORK/repo-inc"; FULL="$WORK/repo-full"
rm -rf "$INC" "$FULL"
cp -a "$REPO" "$INC"
mkdir -p "$INC/pool/delta/3.1-1"; cp -p "$DELTA" "$INC/pool/delta/3.1-1/"
cp -a "$INC" "$FULL"
out=$("$DRV" sync "$MOD" "$INC")
printf '%s\n' "$out" | grep -q "files=5 indexed=3 parsed=1 stale=0 .*changed=1 .*rc=0" || fail "add: $out"
"$DRV" sync "$MOD" "$FULL" full | grep -q "indexed=0 parsed=4 .*rc=0" || fail "full render"
diff -r "$INC/repodata" "$FULL/repodata" >/dev/null || fail "incremental render differs from full render"
[ "$(ls "$INC/repodata" | wc -l)" = 4 ] || fail "old repodata not pruned"
ok "added package: incremental render byte-identical to full render"

# reuse really reuses: package files that were indexed are made unreadable
# garbage after the sync; the render must not need them
REUSE="$WORK/repo-reuse"
rm -rf "$REUSE"; cp -a "$INC" "$REUSE"
mkdir -p "$REUSE/pool/delta/3.3-1"; cp -p "$DELTA" "$REUSE/pool/delta/3.3-1/delta-3.3.rpm"
GARBAGE='for f in $(find '"$REUSE"'/pool -name "*.rpm" ! -name delta-3.3.rpm); do s=$(stat -c%s $f); head -c $s /dev/zero > $f; done'
out=$(RPM_TAMPER_CMD="$GARBAGE" "$DRV" sync "$MOD" "$REUSE")
printf '%s\n' "$out" | grep -q "indexed=4 parsed=1 .*rc=0" || fail "reuse without package files: $out"
ok "unchanged fragments reused without reading their package files"

RM="$WORK/repo-rm"
rm -rf "$RM" "$FULL"; cp -a "$INC" "$RM"; rm -rf "$RM/pool/beta"; cp -a "$RM" "$FULL"
out=$("$DRV" sync "$MOD" "$RM")
printf '%s\n' "$out" | grep -q "indexed=3 parsed=0 stale=1 .*changed=1 .*rc=0" || fail "remove: $out"
"$DRV" sync "$MOD" "$FULL" full >/dev/null
diff -r "$RM/repodata" "$FULL/repodata" >/dev/null || fail "incremental removal differs from full render"
ok "removed package: incremental render byte-identical to full render"

# tamper: the published documents change between indexing and rendering, so
# every beacon is off by some bytes -> fragments are re-rendered from the files
TAMPER="$WORK/repo-tamper"
rm -rf "$TAMPER"; cp -a "$INC" "$TAMPER"
mkdir -p "$TAMPER/pool/delta/3.2-1"; cp -p "$DELTA" "$TAMPER/pool/delta/3.2-1/delta-3.2.rpm"
rm -rf "$FULL"; cp -a "$TAMPER" "$FULL"
cat > "$WORK/tamper.py" <<'PY'
import glob, gzip, sys
for f in glob.glob(sys.argv[1] + "/repodata/*.xml.gz"):
    data = gzip.decompress(open(f, "rb").read())
    data = data.replace(b"?>\n", b"?>\n<!-- shifted -->\n", 1)
    open(f, "wb").write(gzip.compress(data))
PY
out=$(RPM_TAMPER_CMD="python3 $WORK/tamper.py $TAMPER" "$DRV" sync "$MOD" "$TAMPER")
printf '%s\n' "$out" | grep -q "indexed=4 parsed=1 .*rc=0" || fail "tamper sync: $out"
"$DRV" sync "$MOD" "$FULL" full >/dev/null
diff -r "$TAMPER/repodata" "$FULL/repodata" >/dev/null || fail "beacon fallback differs from full render"
ok "broken beacons: fragments re-rendered from package files, output identical"

# meta package groups (repository attributes from repoctld) -> comps.xml
GRP="$WORK/repo-groups"; rm -rf "$GRP"; cp -a "$FULL" "$GRP"
GATTR=(groups="tools empty" group.tools.name="Tool set" group.tools.description="Alpha & delta"
       group.tools.packages="alpha delta nope" group.empty.packages="nope")
"$DRV" sync "$MOD" "$GRP" full "${GATTR[@]}" | grep -q "rc=0" || fail "groups render"
python3 - "$GRP" <<'PY' || fail "comps validation"
import gzip, hashlib, os, sys, xml.etree.ElementTree as ET
repo = sys.argv[1]
ns = {"r": "http://linux.duke.edu/metadata/repo"}
md = ET.parse(os.path.join(repo, "repodata/repomd.xml")).getroot()
data = {d.get("type"): d for d in md.findall("r:data", ns)}
assert "group" in data and "group_gz" in data, data.keys()
plain = open(os.path.join(repo, data["group"].find("r:location", ns).get("href")), "rb").read()
gz = open(os.path.join(repo, data["group_gz"].find("r:location", ns).get("href")), "rb").read()
assert hashlib.sha256(plain).hexdigest() == data["group"].find("r:checksum", ns).text
assert hashlib.sha256(gz).hexdigest() == data["group_gz"].find("r:checksum", ns).text
assert gzip.decompress(gz) == plain
c = ET.fromstring(plain)
groups = {g.find("id").text: g for g in c.findall("group")}
assert list(groups) == ["tools", "empty"], list(groups)
t = groups["tools"]
assert t.find("name").text == "Tool set" and t.find("description").text == "Alpha & delta"
assert [p.text for p in t.find("packagelist")] == ["alpha", "delta"]
assert len(groups["empty"].find("packagelist")) == 0
assert groups["empty"].find("name").text == "empty"
PY
before=$(cd "$GRP/repodata" && sha256sum * | sort)
"$DRV" sync "$MOD" "$GRP" "${GATTR[@]}" | grep -q "rc=0" || fail "groups incremental render"
after=$(cd "$GRP/repodata" && sha256sum * | sort)
[ "$before" = "$after" ] || fail "incremental render with unchanged groups changed repodata"
NOGRP="$WORK/repo-nogroups"; rm -rf "$NOGRP"; cp -a "$GRP" "$NOGRP"
"$DRV" sync "$MOD" "$NOGRP" full | grep -q "rc=0" || fail "render without groups"
diff -r "$NOGRP/repodata" "$FULL/repodata" >/dev/null || fail "groups removed: repodata differs from a repository without groups"
ok "meta groups: comps.xml (group + group_gz), unknown members skipped, idempotent, removable"

# 6. mload of primary.xml.gz
prim=$(ls "$REPO"/repodata/*-primary.xml.gz)
out=$("$DRV" mload "$MOD" "$prim") || fail "mload"
for n in alpha beta gamma; do printf '%s\n' "$out" | grep -q "^$n	" || fail "mload lost $n"; done
printf '%s\n' "$out" | grep -q '^alpha	2:1.0-1	generic	pool/alpha/2:1.0-1/' || fail "mload location"
ok "primary.xml.gz parsed back into a repository"

# 7. graph + summary through the module
out=$("$DRV" graph "$MOD" "$REPO")
printf '%s\n' "$out" | grep -qx 'alpha -> beta' || fail "graph edge alpha->beta"
printf '%s\n' "$out" | grep -qx 'packages: 3' || fail "summary"
ok "graph/summary/registry render"

# 8. memory round trip
f=$(printf '%s\n' "${RPMS[@]}" | grep /gamma-)
"$DRV" roundtrip "$MOD" "$f" | grep -q 'same=1' || fail "mflush/mload round trip"
ok "mflush/mload round trip"

# 9. build a new rpm from the model and verify it with rpm itself
NEW="$WORK/built.rpm"
"$DRV" build "$MOD" "$NEW" | grep -q 'build rc=0' || fail "build"
rpm -qip "$NEW" >/dev/null 2>&1 || fail "rpm -qip rejects built package"
rpm -K --nosignature "$NEW" 2>&1 | grep -q 'digests OK' || { rpm -Kv --nosignature "$NEW"; fail "rpm -K"; }
[ "$(rpm -qp --qf '%{NAME}-%{EPOCH}:%{VERSION}-%{RELEASE}.%{ARCH}' "$NEW" 2>/dev/null)" = "built-3:2.5-7.x86_64" ] || fail "built nevra"
[ "$(rpm -qpl "$NEW" 2>/dev/null | sort | tr '\n' ' ')" = "/etc/built.conf /usr/bin/built /usr/bin/built-link /usr/share/built /usr/share/built/data.txt " ] || fail "built file list"
rpm -qp --requires "$NEW" 2>/dev/null | grep -qx 'beta >= 0.9' || fail "built requires"
rpm -qp --provides "$NEW" 2>/dev/null | grep -qx 'built = 3:2.5-7' || fail "built self provide"
X="$WORK/extract"; rm -rf "$X"; mkdir -p "$X"
(cd "$X" && rpm2cpio "$NEW" | cpio -idm --quiet)
[ "$(cat "$X/usr/bin/built")" = "$(printf '#!/bin/sh\necho built')" ] || fail "payload content"
[ "$(readlink "$X/usr/bin/built-link")" = "built" ] || fail "payload symlink"
[ -x "$X/usr/bin/built" ] || fail "payload mode"
ok "built rpm accepted by rpm -qip, rpm -K and rpm2cpio"

# 9b. metadata editing (packlib_package_rewrite): header rewritten, payload kept
RWD="$WORK/rewrite_driver"
gcc -std=c17 -Wall -Wextra -Werror -o "$RWD" "$HERE/../rewrite_driver.c" \
    -I"$SRC/packlib/include" -L"$BUILD/packlib" -lpacklib -Wl,-rpath,"$BUILD/packlib"
[ "$("$RWD" "$MOD" --has-symbol)" = yes ] || fail "packlib_package_rewrite not exported"
SRCRPM=$(printf '%s\n' "${RPMS[@]}" | grep '/alpha-' | head -1)
EDRPM="$WORK/alpha-1.1-2.noarch.rpm"
rm -f "$EDRPM"
"$RWD" "$MOD" "$SRCRPM" "$EDRPM" "summary=alpha edited" "description=Edited description." \
    "version=2:1.1-2" "+requires=coreutils >= 8" "-requires=libbeta" "license=Apache-2.0" \
    "url=https://alpha.invalid" > "$WORK/rewrite.txt" || fail "rewrite alpha"
rpm -K "$EDRPM" 2>&1 | grep -q 'digests OK' || { rpm -Kv "$EDRPM"; fail "rewrite: rpm -K"; }
[ "$(rpm -qp --qf '%{NAME}|%{EPOCH}:%{VERSION}|%{RELEASE}|%{SUMMARY}|%{LICENSE}|%{URL}' "$EDRPM" 2>/dev/null)" = \
  "alpha|2:1.1|2|alpha edited|Apache-2.0|https://alpha.invalid" ] || fail "rewrite: header fields"
rpm -qp --qf '%{DESCRIPTION}' "$EDRPM" 2>/dev/null | grep -qx "Edited description." || fail "rewrite: description"
req=$(rpm -qp --requires "$EDRPM" 2>/dev/null)
printf '%s\n' "$req" | grep -qx 'coreutils >= 8' || fail "rewrite: added requires"
printf '%s\n' "$req" | grep -q '^libbeta' && fail "rewrite: removed requires still present"
printf '%s\n' "$req" | grep -qx 'beta >= 0.9' || fail "rewrite: kept requires"
printf '%s\n' "$req" | grep -q '^rpmlib(' || fail "rewrite: rpmlib() requires dropped"
[ "$(rpm -qp --qf '[%{REQUIRENAME} %{REQUIREFLAGS}\n]' "$SRCRPM" 2>/dev/null | grep '^/bin/sh ')" = \
  "$(rpm -qp --qf '[%{REQUIRENAME} %{REQUIREFLAGS}\n]' "$EDRPM" 2>/dev/null | grep '^/bin/sh ')" ] \
    || fail "rewrite: Requires(pre) flags not preserved"
rpm -qp --provides "$EDRPM" 2>/dev/null | grep -qx 'alpha = 2:1.1-2' || fail "rewrite: self-provide"
rpm -qp --provides "$EDRPM" 2>/dev/null | grep -q ':1.0-1' && fail "rewrite: stale provide of the old version"
[ "$(rpm -qplv "$SRCRPM" 2>/dev/null)" = "$(rpm -qplv "$EDRPM" 2>/dev/null)" ] || fail "rewrite: file list"
[ "$(rpm -qp --scripts "$SRCRPM" 2>/dev/null)" = "$(rpm -qp --scripts "$EDRPM" 2>/dev/null)" ] || fail "rewrite: scripts"
[ "$(rpm -qp --configfiles "$SRCRPM" 2>/dev/null)" = "$(rpm -qp --configfiles "$EDRPM" 2>/dev/null)" ] || fail "rewrite: config files"
[ "$(rpm2cpio "$SRCRPM" | sha256sum)" = "$(rpm2cpio "$EDRPM" | sha256sum)" ] || fail "rewrite: payload changed"
[ "$(rpm -qp --qf '%{PAYLOADDIGEST}' "$SRCRPM" 2>/dev/null)" = "$(rpm -qp --qf '%{PAYLOADDIGEST}' "$EDRPM" 2>/dev/null)" ] \
    || fail "rewrite: payload digest"
"$RWD" "$MOD" "$EDRPM" "$EDRPM" "summary=x" >/dev/null 2>&1 && fail "rewrite: dst == src accepted"
ls "$WORK"/*.rndr-progress >/dev/null 2>&1 && fail "rewrite: leftover .rndr-progress"
ok "rewrite: header edited, payload byte-identical, rpm -K digests OK"
if docker image inspect almalinux:9 >/dev/null 2>&1; then
    out=$(docker run --rm -v "$(dirname "$SRCRPM"):/a:ro" -v "$WORK:/b:ro" almalinux:9 sh -c \
        "rpm -i --nodeps /a/$(basename "$SRCRPM") && rpm -U --nodeps /b/$(basename "$EDRPM") &&
         rpm -q alpha && rpm -V --nodeps alpha && echo VERIFIED" 2>&1) || { echo "$out"; fail "rewrite: rpm -U"; }
    printf '%s\n' "$out" | grep -q '^alpha-1.1-2' && printf '%s\n' "$out" | grep -q VERIFIED \
        || { echo "$out"; fail "rewrite: upgrade"; }
    ok "rewrite: almalinux:9 rpm -U upgraded to the edited package, rpm -V clean"
fi

# 10. optional: real dnf against the rendered repository
IMG=""
for i in fedora:latest fedora rockylinux:9 almalinux:9; do
    if docker image inspect "$i" >/dev/null 2>&1; then IMG=$i; break; fi
done
if [ -z "$IMG" ] && command -v docker >/dev/null 2>&1; then
    timeout 120 docker pull -q fedora:latest >/dev/null 2>&1 && IMG=fedora:latest || true
fi
if [ -n "$IMG" ]; then
    out=$(docker run --rm -v "$INC:/repo:ro" "$IMG" sh -c \
        'dnf -q --disablerepo="*" --repofrompath=t,file:///repo --setopt=t.gpgcheck=0 \
             repoquery --requires alpha && dnf -q --disablerepo="*" --repofrompath=t,file:///repo \
             --setopt=t.gpgcheck=0 install -y --downloadonly --destdir /tmp/d alpha delta && ls /tmp/d' 2>&1) \
        || { echo "$out"; fail "dnf against rendered repo"; }
    printf '%s\n' "$out" | grep -q 'alpha-1.0-1.noarch.rpm' || { echo "$out"; fail "dnf download"; }
    printf '%s\n' "$out" | grep -q 'delta-3.1-1.noarch.rpm' || { echo "$out"; fail "dnf download (incremental)"; }
    ok "dnf ($IMG) resolved and downloaded from the incrementally rendered repository"
    out=$(docker run --rm -v "$GRP:/repo:ro" "$IMG" sh -c \
        'o="--disablerepo=* --repofrompath=t,file:///repo --setopt=t.gpgcheck=0";
         dnf -q $o group list --hidden && dnf -q $o group info tools &&
         dnf -q $o groupinstall -y --downloadonly --destdir /tmp/g tools && ls /tmp/g &&
         dnf -q $o install -y --downloadonly --destdir /tmp/h @tools && ls /tmp/h' 2>&1) \
        || { echo "$out"; fail "dnf groupinstall"; }
    [ "$(printf '%s\n' "$out" | grep -c 'alpha-1.0-1.noarch.rpm')" = 2 ] || { echo "$out"; fail "groupinstall alpha"; }
    [ "$(printf '%s\n' "$out" | grep -c '^delta-')" = 2 ] || { echo "$out"; fail "groupinstall delta"; }
    printf '%s\n' "$out" | grep -q 'Tool set' || { echo "$out"; fail "group name"; }
    ok "dnf ($IMG) groupinstall tools / install @tools pulled the group members"
else
    echo "skip - dnf validation (no fedora/rocky image available and pull failed)"
fi
echo "ALL RPM TESTS PASSED"
