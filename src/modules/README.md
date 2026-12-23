# repoctl format modules

A format module is one shared object (`lib<fmt>.so`) loaded explicitly with
`packlib_module_fload()`. packlib and repolib pull every entry point from that
same `dlopen` instance; there is no registry and no second parser type.

Bundled modules: `rpm`, `deb`, `pacman`, `docker` (and the legacy `msi` stub,
disabled by default).

## Exported symbols (exact names, identical prototypes)

| Symbol | Prototype source |
|---|---|
| `packlib_package_fload` / `packlib_package_fflush` | `packlib/package/file.h` |
| `packlib_package_mload` / `packlib_package_mflush` | `packlib/package/mem.h` |
| `packlib_module_name` | `packlib/module.h` |
| `repolib_repository_fload` / `repolib_repository_fflush` | `repolib/repository/file.h` |
| `repolib_repository_mload` / `repolib_repository_mflush` | `repolib/repository/mem.h` |
| `repolib_repository_render`, `repolib_registry_render`, `repolib_graph_render`, `repolib_summary_render` | `repolib/render.h` |
| `<fmt>_memory_wrap`, `<fmt>_memory_unwrap`, `<fmt>_memory_wrap_free` | `include/<fmt>.h` |

Modules include the real library headers for their own definitions, so a
prototype mismatch is a compile error. They are linked with
`-Bsymbolic-functions` and a version script exporting only `packlib_*`,
`repolib_*` and `<fmt>_*`. Internal calls go to `static` functions, never to
the exported names (those would resolve to the library dispatchers).

A module that links against packlib/repolib but lacks a symbol is reported as
"not implemented": both libraries refuse to bind their own dispatcher.

## Package contract

`packlib_package_fload(parser, path)` parses a real package file. On failure
it returns a package with an empty name. On success it fills:

* `name`, `version` (`epoch`, `version`, `release`), `arch`, `summary`,
  `license`, `vendor`
* relations in `deps[]` with `kind` = `PACKLIB_DEP_REQUIRES`, `PROVIDES`,
  `CONFLICTS`, `OBSOLETES`, `RECOMMENDS`, ... and `version_range`
  `"<op> <version>"` (`=`, `>=`, `<=`, `>`, `<`)
* content tree: file list (metadata only, no data) via
  `packlib_package_content_import()`
* attributes (`packlib/attr.h`):
  `description`, `url`, `packager`, `build.time`, `installed.size`,
  `file.name`, `file.size`, `file.mtime`, `file.sha256`, `file.source`
  (absolute path), `canonical.filename` (recommended storage file name),
  and format specific keys prefixed with `<fmt>.`

Version mapping: rpm `E:V-R`; deb `epoch:upstream-revision`; pacman
`epoch:pkgver-pkgrel`; docker `version = tag`, empty release.

`packlib_package_fflush(parser, pkg, path)`:
* content tree carries file data -> build a new package from the model;
* otherwise, `file.source` exists -> copy the original bytes verbatim;
* otherwise `PACKLIB_ERR_UNSUPPORTED`.

`mload`/`mflush` use the memory convention: 8-byte little-endian length
followed by the raw package bytes (`<fmt>_memory_wrap/unwrap`).

## Repository contract

* `repolib_repository_fload(parser, dir)` loads a directory in the repolib
  storage layout (`repolib/storage.h`), skipping disabled packages; every
  package gets the `location` attribute (path relative to `dir`).
* `repolib_repository_render(parser, repo, target)`:
  `target` NULL/"" -> serialized bundle (`repolib/bundle.h`) with every
  metadata file; `target` = bundle path -> raw bytes of that file.
* `repolib_repository_fflush(parser, repo, dir)` renders and applies the
  bundle below `dir`; `mflush` returns the serialized bundle.
* `repolib_repository_mload(parser, data, size)` parses the format's primary
  index (rpm `primary.xml[.gz]`, deb `Packages[.gz]`, pacman `*.db`,
  docker `v2/_catalog` + tag lists) into a repository object.
* registry/graph/summary render: text, Graphviz DOT, `key: value` text.

## Incremental contract (optional symbols, `repolib/index.h`)

A module may export two more symbols; repolib and repoctld detect them with
`repolib_module_has_index()` / `repolib_module_has_import()` and fall back to
"parse every package + full render" when they are missing.

* `repolib_repository_index(parser, dir, &repo)` rebuilds the repository
  object from the module's **own rendered metadata** (no package parsing).
  Every record carries:
  * `location` -- stored file relative to `dir`, `file.size` -- its size
    (callers compare it, and the mtime, with the pool to detect staleness);
  * `segment` -- `"<part> <offset> <length>"` (repeatable): where the record
    lives inside a rendered metadata part, offsets counted in the
    *decompressed* bytes; these are the "beacons" used by the composer;
  * `alias` (repeatable) where the format stores aliases (docker tags).
* `repolib_repository_import(parser, dir, file, pkg, version, flags, &location)`
  places an uploaded file into the repository itself (docker: unpack layers
  into the deduplicated blob store). `REPOLIB_IMPORT_FORCE` replaces an
  existing version. Without it repoctld copies the file to
  `pool/<name>/<version>/<file>`.
* `repolib_repository_sync(parser, dir, flags, &repo, &stats)` (repolib, not
  the module) combines both: index, stat the pool, parse only new or changed
  files, drop stale records. `REPOLIB_SYNC_FULL` skips the index.

### Reusing segments when rendering

When the repository attribute `render.base` is a non-empty directory, the
renderer loads the previous part (`mc_part_load`) and builds the new one with
the composer (`repolib/segment.h`): `repolib_composer_reuse()` copies a
record's old bytes after checking that they still start with the expected
beacon (the record's opening bytes, e.g. its `Package: foo` / `<name>foo</name>` line); on mismatch it returns
`REPOLIB_ERR_CONFLICT` and the module renders that record fresh. Only new or
changed records are serialised. `render.base` empty or absent -> full render.
Attribute changes require a full render (repoctld does this on reload).

### Bundles and atomic files

The bundle entry kind `KEEP` (`repolib_bundle_add_keep`) marks a path the
render did not rewrite but which must survive the `PRUNE` of its directory
(docker blobs). Every file is written to `<dest>.rndr-progress` next to the
destination, fsynced and renamed; the `.rndr-progress` file is the only
temporary artefact and never outlives a render (repoctld removes leftovers on
start).

### Optional: package rewrite (editor)

`packlib_package_rewrite(parser, edited, src_path, dst_path)` (declared in
`packlib/package/rewrite.h`) writes `dst_path` = the file `src_path` with its
metadata replaced by the `edited` model: name, version, arch, summary, license,
vendor, the attributes `description`, `url`, `packager`/`maintainer`,
`group`/`section` and all relation kinds. The payload is copied byte for byte;
signatures become invalid and are dropped. rpm, deb and pacman implement it.

### Package groups

Meta groups arrive as repository attributes: `groups` (space separated ids) and
`group.<id>.name`, `.description`, `.version`, `.packages`. rpm renders
`comps.xml` (+ `.gz`, both in `repomd.xml`), deb and pacman render a
deterministic meta-package under `groups/<id>/` that depends on the members
(pacman links it from `os/<arch>/`). Indexers ignore `groups/`; the previous
meta-package is pruned when the version changes. Semantic groups never reach
the module.

Repository attributes read by the renderers (set by repoctld from the
`repository { ... }` block):

| Module | Attributes |
|---|---|
| rpm | `checksum` (`sha256`) |
| deb | `distribution` (`stable`), `component` (`main`), `origin`, `label`, `description`, `architectures` |
| pacman | `db_name` (repository name), `architectures` (`x86_64`) |
| docker | none |

## Rendered layout (relative to the repository directory)

* rpm: `repodata/<sha256>-{primary,filelists,other}.xml.gz`, `repodata/repomd.xml`
* deb: `dists/<dist>/Release`, `dists/<dist>/<comp>/binary-<arch>/Packages{,.gz}`
* pacman: `os/<arch>/<db>.db{,.tar.gz}`, `os/<arch>/<db>.files{,.tar.gz}`,
  `os/<arch>/<package file>` -> `../../pool/...` symlinks
* docker: `v2/_catalog`, `v2/<name>/tags/list`, `v2/<name>/manifests/<tag|digest>`,
  `v2/<name>/blobs/sha256:<digest>` -> relative symlinks into `blobs/sha256/<hex>`

Package files themselves live in `pool/<name>/<version>/<file>`. The docker
module stores an image as `pool/<name>/<tag>/manifest.json` plus layers and
config in the repository-wide content-addressed store `blobs/sha256/<hex>`:
a layer shared by several images is stored once. Unreferenced blobs are
removed by the next incremental render (blobs of disabled tags are kept).
Old `pool/<name>/<tag>/image.tar` entries are still read.
