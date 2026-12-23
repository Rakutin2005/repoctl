# docker module (`libdocker.so`)

Turns `docker save` archives into a static, pull-only Docker Registry v2 tree
that nginx can serve. No registry daemon is involved.

## Package = image archive

Accepted input (uncompressed tar, as written by `docker save` / `docker image save`):

* legacy docker-archive: `manifest.json` + `<config>.json` + `<id>/layer.tar`
* Docker >= 25 / containerd store: OCI layout (`oci-layout`, `index.json`,
  `blobs/sha256/*`) plus `manifest.json`
* plain OCI image layout archives (no `manifest.json`); the name then comes
  from the `org.opencontainers.image.ref.name` / `io.containerd.image.name`
  annotation and must be a full `name:tag` reference

Mapping:

| package_t | source |
|---|---|
| name | first RepoTag / annotation, registry host stripped (`docker.io/library/` too) |
| version | tag (release empty) |
| arch | config `architecture` (`386`, `amd64`, `arm64`, ...) |
| summary / license / vendor / url | OCI labels `title`/`description`, `licenses`, `vendor`, `url`/`source` |
| requires | label `org.opencontainers.image.base.name` -> `<base> = <tag>` |
| provides | `<name> = <tag>` |
| content tree | `/config.json`, `/layers/NN-<digest>.tar` (metadata only) |

Attributes: `docker.name`, `docker.tag`, `docker.alias` (further tags of the
same name in the archive), `docker.os`, `docker.architecture`,
`docker.variant`, `docker.created`, `docker.manifest` (exact bytes),
`docker.manifest.digest`, `docker.manifest.mediatype`, `docker.config.digest`,
`docker.blob` = `"<digest> <offset> <length> <media type>"` (byte range inside
the stored tar), `docker.layer`, plus the common `file.*`,
`canonical.filename` (`image.tar`), `installed.size`, `build.time`.

Every blob digest is computed from the archive bytes. In an OCI archive a
blob whose content does not match its name is rejected. The archive's own
OCI manifest is served unchanged, so the digest stays the same as in the
source registry. Docker v2 manifests and legacy archives get a synthesized
OCI manifest (layer media type taken from the gzip/zstd magic). Only the
first image of a multi-image archive is used.

## Layer storage (repository layout)

An image is not kept as an archive. `repolib_repository_import()` splits the
uploaded `docker save` / OCI archive into its blobs:

```
<repo>/blobs/sha256/<hex>                  config + layer blobs, ONE copy per repository
<repo>/pool/<name>/<tag>/manifest.json     the image manifest (exact registry bytes)
<repo>/pool/<name>/<tag>.disabled/...      disabled image (unpublished, blobs kept)
<repo>/pool/<name>/<alias> -> <tag>        alias = extra tag (repoctld)
```

* every blob is written as `<blob>.rndr-progress`, fsynced, its sha256 checked
  against the digest, then renamed; a blob that already exists with the same
  size is reused (images sharing base layers store them once);
* the manifest is written atomically (`manifest.json.rndr-progress` + rename);
  its digest therefore stays the one of the source registry;
* an existing `<tag>` (or `<tag>.disabled`) without `REPOLIB_IMPORT_FORCE` ->
  `REPOLIB_ERR_CONFLICT`; with FORCE the manifest is replaced and a legacy
  `image.tar` in that directory is removed;
* the uploaded archive is consumed (unlinked). Further RepoTags of the archive
  are not kept: tags beyond the version are repoctld aliases.

`packlib_package_fload()` accepts both an archive and a stored `manifest.json`
(name and tag come from the pool path, the config is read from the nearest
ancestor holding `blobs/sha256/<config>`). Stored packages carry
`docker.storage=layers`, `canonical.filename=manifest.json` and
`docker.blob="<digest> 0 <size> <media type>"`. `fflush`/`mflush` of a stored
image write a loadable archive (OCI layout + `manifest.json`) from the blob
store; a package whose content tree carries data is built into a new
single-layer image; otherwise `file.source` is copied. `mload`: 8-byte LE
length + archive bytes.

Legacy repositories (`pool/<name>/<tag>/image.tar`) keep working: their blobs
are rendered as byte-range copies out of the tar until the image is uploaded
again.

## Index (state from the rendered tree)

`repolib_repository_index(dir)` rebuilds the register from `v2/_catalog`,
`v2/<name>/tags/list`, the manifests and the config blobs -- no archive is
opened. Per tag the pool entry decides: a symlink is an alias (attr `alias`
on its target), `image.tar` is legacy (left to the caller, which parses it),
otherwise a package with `location=pool/<name>/<tag>/manifest.json` and
`file.size` = manifest size. No segments are needed: every metadata file is
rendered from the package attributes. `REPOLIB_ERR_NOT_FOUND` when nothing
was rendered.

## Serving

See `tests/modules/docker/nginx-registry.conf.example`. Key points: return
`{}` on `/v2/`, serve manifests as
`application/vnd.oci.image.manifest.v1+json`, and use TLS or the client's
`insecure-registries` for non-loopback hosts. Push is not supported (static).
