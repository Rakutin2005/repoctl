# AGENTS.md — repoctl software complex

## 0. Purpose

This document is the authoritative technical specification for the `repoctl` software complex.

The system is a **static repository filesystem and metadata generator**.  
It does **not** serve packages itself. It organizes packages into a filesystem layout that can be served by a simple static web server such as nginx.

Core principle:

> `repoctld` writes packages and repository metadata into the filesystem.  
> If `repoctld` stops, package download and repository browsing still work through normal static file serving.

---

## 1. Original user requirements / prompts

### Prompt 1 — packlib extensibility

Using `packlib`, any developer must be able to create their own package type / module and work with it.

Requirements:
- `packlib` is only an abstraction for individual packages.
- No implicit, static, hidden, or background behavior.
- All functions are called directly by the developer or from other explicit functions.
- No local fixed buffers.
- No static local variables.
- 0 bytes of library-owned runtime state.
- Modules are independent subprojects relative to parent `src/`.

### Prompt 2 — arbitrary parser / package type

Using `packlib`, a developer can create their own parser and an absolutely arbitrary package type, which can be embedded into any system.

Requirements:
- A module exports the exact package parser symbols.
- A module can be loaded explicitly through `packlib_module_fload()`.
- Sibling libraries can obtain symbols from the same `dlopen` instance using `packlib_module_symbol()`.
- Parser implementation is fully owned by the module.

### Prompt 3 — repolib

Using `repolib`, a developer can create their own repository or package register, including:

3.1. Repositories of modules loaded at runtime.  
3.2. Repositories of packages on disk.  
3.3. Repositories for a custom package manager.  
3.4. CI/CD artifact versioning and accounting for arbitrary artifacts, not only software packages.  
3.5. An Artifactory-like service.

Requirements:
- `repolib` is only an abstraction for repositories/registers of packages.
- `repolib` supports version lines, registers, dependency graph, summaries, filesystem and in-memory objects.
- Serialization/render functions are pulled from the same module file/instance used by `packlib_package_parser_t` / `package_parser_t`.
- No second parser type.
- No implicit/static/hidden/background behavior.

### Prompt 4 — repoctl / repoctld

`repoctld` is software that helps determine filesystem structure and metadata information in a way regular package managers can read.

It provides:
- ONLY filesystem structure.
- Organization of all packages into the filesystem.

Example:
- For RHEL it implements the `repodata` directory and related metadata.

Properties:
- Hosted and controlled through a UNIX socket.
- Clients may be CLI or HTTP REST; client type is not an obligation of this software.
- Main daemon and worker name with socket is `repoctld`.
- Purpose of `repoctld` is only to write packages into the right place in the filesystem, where root is specified in configuration file, and rendering repodata or analogs.
- ALL CONFIGS STRICTLY IN NGINX-LIKE STYLE.
- NO STATE FILES.
- `repoctld` works only via configuration files and parsing `repodata` and analogs.
- All changes are immediately applied to filesystem and/or `repoctld` configuration.
- `repoctl` is both the whole system name and the CLI client for managing `repoctld`.
- `repoctl` allows:
  - upload
  - register
  - aliases
  - incrementing versions
  - building graphs
  - searching dependencies
  - getting information
  - disabling
  - deleting
  - altering
  - other operations over packages in repository served by `repoctld`
- `repoctl` also parses, reads, inspects, and alters packages not in repository under `repoctld`.
- It takes `repoctld` configs for finding parsers and common configs.
- When a local file is specified for inspection, it inspects only the LOCAL file without interacting with the UNIX socket of `repoctld`.
- It is a universal interface and utility for packages and `repoctld` management.

Paths:
- `src/repoctld`
- `src/repoctl`

### Prompt 5 — repoctlws

`repoctlws` serves a UNIX or regular network socket with HTTP protocol and provides REST API interface to communicate and work with `repoctld` main socket.

Implementation style:
- Same as regular `repoctld` client.

Authentication / authorization:
- Supports authentications, RBAC and ACL based on system users.
- Methods:
  - Basic Auth
  - OAuth
  - Kerberos auth
- Users, ACL and roles may be mapped either from configuration file or from SSSD/PAM authentication system on host.

Paths:
- `src/repoctlws`

### Prompt 6 — completeness question

Question: is this enough for a complete software complex for providing multiple software repositories for different OS types?

Final goal:
- Build a generator of filesystem structure and package metadata.
- The result must be servable by simple nginx or another web service.
- REST API is needed only for CI/CD automation.
- The filesystem structure must be as static and simple as possible.
- If `repoctld` dies, file distribution must still work and allow downloading packages normally.

---

## 2. Global architecture

```text
┌──────────────────────────────────────────────────────────────┐
│                        repoctl system                        │
├──────────────────────────────────────────────────────────────┤
│ packlib          │ individual package abstraction           │
│ repolib          │ repository/register abstraction          │
│ modules/*        │ format-specific native implementations   │
│ repoctld         │ filesystem writer + metadata renderer    │
│ repoctl          │ CLI client + local package utility       │
│ repoctlws        │ HTTP/REST gateway + auth/RBAC/ACL        │
│ ui/              │ React web UI (static, uses the REST API) │
└──────────────────────────────────────────────────────────────┘

Deployment pattern (see INSTALL.md):

  https://<hostname>/          UI (/usr/share/repoctl/ui) + /api/ -> repoctlws
  https://<name>.<hostname>/   repository <name> = /var/lib/repoctl/repos/<name>
```

Data flow:

```text
client (repoctl / repoctlws / CI)
        │
        ▼
repoctld UNIX socket
        │
        ▼
filesystem root (configured)
        │
        ▼
static web server (nginx) serves files and metadata
```

---

## 3. Components and responsibilities

### 3.1 `src/packlib`

Responsibility:
- Individual package abstraction only.
- Package lifecycle.
- Package metadata.
- Dependencies.
- Scripts.
- Diffs.
- Content tree.
- Install/remove/verify helpers.
- Module loading.

Constraints:
- No global mutable state.
- No static local variables.
- No hidden caches.
- No background work.
- All state lives in explicit objects.

Key files:
- `include/packlib/*.h`
- `src/packlib/*.c`

Key symbols:
- `packlib_package_create`
- `packlib_package_fload`
- `packlib_package_fflush`
- `packlib_package_mload`
- `packlib_package_mflush`
- `packlib_module_fload`
- `packlib_module_probe`
- `packlib_module_name`
- `packlib_module_symbol`
- `packlib_module_unload`

### 3.2 `src/repolib`

Responsibility:
- Repository/register abstraction only.
- Version lines.
- Register records.
- Dependency graph.
- Summary.
- Filesystem and in-memory repository objects.
- Rendering dispatch to format module.

Constraints:
- Uses the exact same `const package_parser_t *`.
- No second parser type.
- Rendering is not implemented by repolib itself.
- Missing symbol means `REPOLIB_ERR_NOT_IMPLEMENTED`.

Key files:
- `include/repolib/*.h`
- `src/repolib/*.c`

Key symbols:
- `repolib_repository_create`
- `repolib_repository_destroy`
- `repolib_repository_clone`
- `repolib_repository_record_add`
- `repolib_repository_record_find`
- `repolib_version_line_insert_sorted`
- `repolib_graph_build`
- `repolib_summary_build`
- `repolib_repository_fload`
- `repolib_repository_fflush`
- `repolib_repository_mload`
- `repolib_repository_mflush`
- `repolib_repository_render`
- `repolib_registry_render`
- `repolib_graph_render`
- `repolib_summary_render`
- `repolib_repository_sync` (index + stat + parse only new/changed files)
- `repolib_module_has_index`, `repolib_module_has_import`
- `repolib_segment_*`, `repolib_composer_*` (segment reuse, `repolib/segment.h`)
- `repolib_bundle_add_keep` (KEEP entries survive PRUNE)

Incremental model (`repolib/index.h`, `repolib/segment.h`):
- State is re-derived from the rendered metadata: the module's `repolib_repository_index`
  returns records with `location`, `file.size` and `segment "<part> <offset> <length>"`
  beacons (offsets in the decompressed part). Beacons live only in memory.
- `render.base` attribute (non-empty) -> the renderer reuses unchanged record bytes from
  the previous part (beacon checked, mismatch -> fresh render of that record).
- Temporary files are `<dest>.rndr-progress` next to the destination (fsync + rename);
  the only transient artefact, never kept.

### 3.3 `src/modules/{rpm,deb,pacman,docker,msi}`

Responsibility:
- Native format implementation.
- Package parsing and serialization.
- Repository serialization/rendering.
- Memory wrapping/unwrapping convention.

Constraints:
- Independent subprojects.
- Each module exports exact required symbols.
- No stubs or metadata-only behavior in final version.
- Strict compile flags.

Required exported symbols:
- `packlib_package_fload`
- `packlib_package_fflush`
- `packlib_package_mload`
- `packlib_package_mflush`
- `packlib_module_name`
- `repolib_repository_fload`
- `repolib_repository_fflush`
- `repolib_repository_mload`
- `repolib_repository_mflush`
- `repolib_repository_render`
- `repolib_registry_render`
- `repolib_graph_render`
- `repolib_summary_render`

Optional symbols (incremental work; absent -> full parse/render fallback):
- `repolib_repository_index` (records from rendered metadata, with beacons)
- `repolib_repository_import` (module-owned placement of an upload, e.g. docker layers)
- `packlib_package_rewrite(parser, edited, src, dst)` (`packlib/package/rewrite.h`): rewrite
  the metadata of a stored package file from an edited model, payload preserved, signatures
  dropped; used by the package editor (`EDIT`). rpm, deb, pacman; absent -> `ENOTSUP`.

Package groups (repository attributes set by repoctld for meta groups):
`groups` (ids), `group.<id>.{name,description,version,packages}`. Rendering:
rpm -> `repodata/<sha>-comps.xml[.gz]` (`dnf groupinstall`), deb -> meta-package
`groups/<id>/<id>_<ver>_all.deb` + Packages stanza, pacman -> meta-package
`groups/<id>/<id>-<ver>-1-any.pkg.tar.zst` linked from `os/<arch>/`. Indexers skip `groups/`.

Render convention: `repolib_repository_render(parser, repo, NULL, ...)` returns a
serialized `repolib_bundle_t` (all metadata files); every render prototype
takes `parser` first, identical to the repolib dispatcher (see `src/modules/README.md`).

Memory convention:
- `packlib_package_mload` receives an 8-byte little-endian length prefix followed by payload bytes.
- Helpers:
  - `<fmt>_memory_wrap`
  - `<fmt>_memory_unwrap`

### 3.4 `src/repoctld`

Responsibility:
- Multithreaded daemon with a UNIX socket.
- Reads nginx-like config (`include` supported).
- Writes packages into `<repo>/pool/<name>/<version>/<file>` (or through the module's `import`).
- Renders repository metadata through the module (`repolib_repository_render` -> bundle -> atomic `repolib_bundle_fflush`), incrementally (`render.base`).
- No state files: the in-memory records (slim: no content trees, no package bytes) are re-derived from the rendered metadata + `pool/` stat on start and after every render; SHOW/FILES parse the stored file on demand.
- Immediate filesystem application.

Threading:
- Main thread: `poll` accept loop; reads the request line with a deadline; answers
  `PING`/`STATUS` inline (never blocks: no locks held by workers, no NSS lookups);
  everything else goes to a detached client thread (`max_clients`).
- `workers` job threads: all mutations are jobs (`register`, `delete`, `disable`, `enable`,
  `alias`, `unalias`, `render`, `load`, `edit`); jobs of one repository are taken as a batch
  with one render; repositories proceed in parallel. `reload`, `repo-create`, `repo-delete`,
  `group-set`, `group-delete` are exclusive (barrier) jobs.
- Per-repository rwlock; refcounted repository, module and config snapshots.
- Clients wait for their job by default; `async` returns `OK queued <id>`. Job history is
  in memory only (`job_history`).
- Startup: one `load` job per repository (clean `.incoming` and stray `*.rndr-progress`),
  records per `start_from`: `auto` (index + stat, parse only files the metadata does not
  describe), `metadata` (index + stat, parse nothing: undescribed files become path-derived
  stub records, `pending`, parsed before the next render or by SHOW), `pool` (ignore the
  metadata, parse every file). Disabled versions are never parsed on load (stubs). Render only
  if the metadata is out of date (`render_on_start auto|always|never`). The socket answers
  immediately. `LOAD` repeats a load on demand.

Config (`daemon { }`): `root`, `socket`, `socket_mode`, `socket_group`, `allow_user`,
`allow_group`, `max_upload`, `timeout`, `repository_dir`, `log_level`, `workers` (4),
`max_clients` (128), `job_history` (256), `render_on_start` (auto), `start_from` (auto;
also allowed in a `repository` block, not passed as an attribute).

Protocol (`src/common/include/rc_proto.h`): one request per connection,
`VERB arg...\n` with percent-encoded arguments, optional raw payload for
UPLOAD; reply `OK [text]` + body (tabular bodies start with `#col\tcol`) or
`ERR <code> <text>`.

Commands:
- `PING`, `STATUS`, `INFO`, `HELP`, `REPOS`, `REPO <repo>`
- `JOBS [repo|*]`, `JOB <id> [wait]`
- `NAMES <repo> [pattern] [offset] [limit] [group]` (a package is a NAME: versions, latest, enabled/disabled, aliases, groups; `OK total=`)
- `USAGE [repo|*]` (allocated bytes per repository: packages/metadata/staging, `OK used= size= free= avail=` of the filesystem holding `root`)
- `LIST <repo> [name]` (stored versions/files), `SHOW <repo> <name> [version|alias] [file]`, `FILES <repo> <name> [version]`
- `UPLOAD <repo> <filename> <size> [force] [async]` + bytes (bytes are staged, registration is a job)
- `DELETE <repo> <name> [version]`
- `DISABLE` / `ENABLE <repo> <name> <version>` (rename to/from `<version>.disabled`)
- `ALIAS <repo> <name> <alias> <version>`, `UNALIAS <repo> <name> <alias>` (relative symlinks)
- `INCREMENT <repo> <name> [major|minor|patch|release|auto]` (computes the next version)
- `SEARCH <repo|*> <pattern>`, `DEPS <repo> <name> [version]`, `RDEPS <repo> <name>`
- `GRAPH <repo> [dot|text]`, `SUMMARY <repo>`
- `RENDER [repo|*] [full] [async]`, `RELOAD` (also SIGHUP)
- `LOAD [repo|*] [auto|metadata|pool] [async]` (re-derive the records now; renders if the
  metadata is out of date; `REPO` shows `start_from`, `loaded_mode`, `load_ms`, `unparsed`)
- `REPO-CREATE <name> <format> [key=value...]` (writes `repository_dir/<name>.conf`), `REPO-DELETE <name> [purge]`
- `MIGRATE <src> <dst> <name> [version|alias|*] [copy|move] [force]` (same format; the stored file
  is exported through the module and registered in `dst`; `move` deletes from `src` after success;
  reply table `#name version file from to state message`, partial failure -> `EPARTIAL`)
- `EDIT <repo> <name> <version> key=value...` (keys: `name version arch summary license vendor
  description url packager|maintainer group|section` and relations `requires provides conflicts
  obsoletes recommends suggests supplements enhances`; relations separated by `,`/newline,
  `a | b` alternatives, `(pre)` suffix; same version -> replaced in place, new version -> added
  alongside the old one)
- `GROUPS <repo>`, `GROUP-SET <repo> <id> key=value...` (`type meta|semantic`, `name`,
  `description`, `version`, `packages`, `add`, `remove`; a membership change bumps a meta group's
  version), `GROUP-DELETE <repo> <id>`. Groups live in `repository_dir/<repo>.groups.conf`
  (`groups <repo> { group <id> { ... } }`, editable) or inline in `repository { group <id> {...} }`
  (read-only); the command waits for the re-render.

Constraints:
- Works only via config files and the filesystem layout; metadata is regenerated, never read back as state.
- Peer check via `SO_PEERCRED` (`allow_user`, `allow_group`) on top of socket mode/group.
- All writes are atomic (temp file + fsync + rename); names/versions/paths are validated (no traversal, no shell).

### 3.5 `src/repoctl`

Responsibility:
- CLI client for `repoctld` (all commands above, lowercase; `upload` streams the file).
  `list <repo>` = one row per package name (`--pattern`, `--offset`, `--limit`);
  `list <repo> <name>` / `--files` = versions / stored files; `--async`, `--wait`, `--full`,
  `--force`, `--purge`, `--move`, `--group` flags; `status`, `jobs`, `job`, `usage`,
  `migrate`, `edit`, `groups`, `group-set`, `group-delete`, `load`.
- Universal local package utility that never contacts the socket:
  - `inspect <file> [-f fmt] [--files]` (format auto-detected by the configured modules)
  - `index <fmt> <metadata-file>` (parse primary.xml / Packages / .db / catalog)
  - `render-local <fmt> <dir> [--full] [--check] [k=v...]` (createrepo / apt-ftparchive / repo-add equivalent, incremental via `repolib_repository_sync`)
  - `index-dir <fmt> <dir>` (what the rendered metadata describes)
  - `build <fmt> <staging-dir> -o <file> --name --version [...]` (create rpm/deb/pacman/OCI image)
  - `modules`
- Parses the same `repoctld.conf` (`modules`, `daemon.socket`, optional `client { socket; }`).

### 3.6 `src/repoctlws`

Responsibility:
- HTTP/1.1 REST gateway (`/api/v1/...`) to `repoctld`; one request -> one repoctld command; uploads are streamed.
- Authentication: Basic (config users with crypt(3) hashes, otherwise PAM -> SSSD), OAuth 2.0 Bearer JWT (HS*/RS*/PS*/ES*, iss/aud/exp/nbf), Kerberos SPNEGO (GSSAPI, keytab).
- Groups: config, OAuth groups claim, system NSS (`getgrouplist`: /etc/group, SSSD, LDAP).
- RBAC (admin / maintainer / reader) + ACL (`allow|deny <who> <ops> <repo-globs>`, first match wins).
- Listens on TCP and/or UNIX sockets; TLS is terminated by nginx (default: 127.0.0.1:8080).
- `server.repo_url "https://{name}.<hostname>/"` publishes repository URLs to the UI.

REST API (`/api/v1`, JSON `{"ok", "message", "data" | "text"}`; tabular data -> array of
objects, key/value data -> object, repeated keys -> arrays):

| Method + path | repoctld | role |
|---|---|---|
| `GET /ping`, `/status`, `/info`, `/whoami`, `/config` | PING, STATUS, INFO, -, - | reader |
| `GET /jobs[?repo=]`, `/jobs/{id}[?wait=1]`, `/repos/{r}/jobs` | JOBS, JOB | reader |
| `GET /repos`, `GET /repos/{r}` | REPOS, REPO | reader |
| `POST /repos` (JSON `{name, format, attrs}`), `DELETE /repos/{r}[?purge=1]` | REPO-CREATE, REPO-DELETE | admin |
| `GET /repos/{r}/packages[?q=&offset=&limit=]` | NAMES (one object per package name) | reader |
| `GET /repos/{r}/packages/{name}`, `?name=`, `GET /repos/{r}/files` | LIST | reader |
| `PUT /repos/{r}/packages/{file}[?force=1][&async=1]` (raw body) | UPLOAD (async -> 202 + job) | maintainer |
| `GET /repos/{r}/packages/{name}/{ver}[/files|/deps]` | SHOW, FILES, DEPS | reader |
| `GET /repos/{r}/packages/{name}/rdeps`, `/next-version?part=` | RDEPS, INCREMENT | reader, maintainer |
| `POST /repos/{r}/packages/{name}/{ver}/disable|enable` | DISABLE, ENABLE | maintainer |
| `DELETE /repos/{r}/packages/{name}[/{ver}]` | DELETE | admin |
| `PUT|DELETE /repos/{r}/packages/{name}/aliases/{alias}[?version=]` | ALIAS, UNALIAS | maintainer |
| `GET /repos/{r}/graph?format=dot|text`, `/summary` (text/plain) | GRAPH, SUMMARY | reader |
| `POST /repos/{r}/render[?full=1][&async=1]`, `POST /render`, `POST /reload` | RENDER, RELOAD | maintainer, admin |
| `GET /search?q=&repo=` | SEARCH | reader |
| `POST /repos/{src}/packages/{name}/migrate?to=&version=&move=1&force=1` | MIGRATE (upload on dst, + delete on src for move) | maintainer |
| `PATCH /repos/{r}/packages/{name}/{ver}[?async=1]` (JSON fields; relations as arrays) | EDIT | maintainer |
| `GET /repos/{r}/groups`, `PUT|DELETE /repos/{r}/groups/{id}` (JSON) | GROUPS, GROUP-SET, GROUP-DELETE | reader, maintainer |
| `GET /repos/{r}/packages?group=` | NAMES filtered by group | reader |
| `GET /usage`, `GET /repos/{r}/usage` | USAGE | reader |
| `POST /repos/{r}/load?mode=auto|metadata|pool[&async=1]`, `POST /load?mode=` | LOAD | maintainer |

Requests with `X-Requested-With` get no Basic challenge (no browser popup).
Login cache: `auth { cache <seconds> [max]; }` (default 300, 4096 entries; 0 = off) reuses a
successful Basic login with its resolved groups/roles; key = HMAC-SHA256(per-process random key,
Authorization header); failures are not cached.

### 3.7 `ui/`

React + TypeScript (Vite) single-page app, static files only:
- dashboard/daemon health, repositories (create with module attribute presets, delete),
  packages (versions, enable/disable, delete, aliases, next version), upload with progress,
  dependency graph, files, relations, search;
- package editor (metadata + relations, `PATCH`), migration between repositories;
- groups tab (meta / semantic), group filter; dashboard shows only package count, group count,
  used and free disk space; per-repository usage on the daemon page;
- UI / repoctlws / repoctld versions in the sidebar (mismatch highlighted);
- "Публикация" page and per-repository "Как загрузить" tab: upload URL, artifact type,
  curl / async / token / CLI / GitLab CI / GitHub Actions / Jenkins / promotion snippets
  (`ui/src/publish.ts`, unit-tested; the curl snippet is executed in `tests/e2e/ui.sh`);
- generator of bash commands registering a repository on clients
  (dnf/yum `.repo`, apt deb822/`.list`, pacman.conf section, docker/podman; optional
  private CA with SHA-256 check) -- `ui/src/connect.ts`, unit-tested and executed
  against real almalinux/debian/archlinux containers (`tests/e2e/connect_clients.sh`).

Constraints:
- Must not become a package authority: stores nothing, serves no repository files.
- Static file serving remains independent of daemon.

## 4. Filesystem layout

Storage (identical for every format, `repolib/storage.h`):

Default `<repo-path>` is `repos/<name>`, i.e. `/var/lib/repoctl/repos/<name>/`.

```text
<root>/<repo-path>/
  pool/<name>/<version>/<file>            enabled package
  pool/<name>/<version>.disabled/<file>   disabled (kept, not indexed, denied by nginx)
  pool/<name>/<alias> -> <version>        alias (relative symlink)
  groups/<id>/<file>                      meta-package of a meta group (deb, pacman)
  .incoming/                              upload staging (hidden)
  blobs/sha256/<hex>                      docker only: deduplicated layers/configs
```

docker stores `pool/<name>/<tag>/manifest.json` (+ blobs) instead of the image archive;
`v2/<name>/blobs/sha256:<d>` are relative symlinks into `blobs/`.

Rendered metadata (module-owned, regenerated atomically):

```text
rpm:    repodata/<sha256>-{primary,filelists,other}.xml.gz, repodata/repomd.xml
deb:    dists/<dist>/Release, dists/<dist>/<comp>/binary-<arch>/{Packages,Packages.gz,Release}
pacman: os/<arch>/<db>.{db,files}[.tar.gz], os/<arch>/<pkgfile> -> ../../pool/...
docker: v2/_catalog, v2/<name>/{tags/list,manifests/<tag|digest>,blobs/sha256:<d>}
```

Properties:
- Static.
- Readable by nginx (`packaging/nginx/repoctl.conf`).
- Survives daemon restart; downloads work while the daemon is down.
- Metadata is generated, not runtime state; it is also the source the daemon restores
  its in-memory state from (no package re-parsing on start).
- Writes go through `<file>.rndr-progress` + rename (denied by nginx, removed on start).

## 5. Configuration style

All configs are nginx-like:

```nginx
daemon {
    root /var/lib/repoctl;
    socket /run/repoctl/repoctld.sock;
    repository_dir /etc/repoctl/repos.d;
}

modules {
    rpm /usr/lib/repoctl/librpm.so;
    deb /usr/lib/repoctl/libdeb.so;
}

repository bookworm {
    format deb;
    path deb;
    distribution bookworm;     # any other directive -> repository attribute
}

include repos.d/*.conf;
```

Full examples: `packaging/etc/repoctl/repoctld.conf`, `packaging/etc/repoctl/repoctlws.conf`.

Rules:
- No JSON.
- No YAML.
- No state files.
- Blocks and directives.
- Semicolon-terminated directives.

---

## 6. Security model

- `repoctld` socket controls mutation.
- Static files are read-only for clients.
- `repoctlws` performs authentication and authorization.
- RBAC:
  - admin: all operations
  - maintainer: upload/register/alias/version
  - reader: list/info/search
- ACL:
  - path-based
  - repository-based
  - operation-based
- Auth sources:
  - config file
  - PAM
  - SSSD

---

## 7. Non-goals

- `repoctld` is not a web server.
- `repoctld` is not a package manager.
- `repoctlws` is not a package authority.
- Libraries do not contain hidden state.
- No implicit background jobs: libraries start no threads; repoctld workers run only
  jobs requested by clients, plus the startup `load` of each repository.

---

## 8. Implementation status

Implemented and tested (`ctest`: 6 suites):
- `packlib`: relations with kinds/flags (requires, provides, conflicts, obsoletes, weak deps, pre, alternatives), attributes, content tree import/walk, module loading with self-symbol guard.
- `repolib`: register, version lines, dependency graph with PROVIDES resolution, summary, repository attributes, bundles (atomic materialisation), storage layout scan.
- Modules `rpm`, `deb`, `pacman`, `docker`: native parsing, native metadata, metadata parsing (`mload`), building packages from the model.
  Validated with real clients: dnf (almalinux:9), apt-get, pacman (archlinux), docker pull/run through nginx.
- `repoctld`, `repoctl`, `repoctlws` as described in section 3, including the threaded
  job model, start from rendered metadata and incremental rendering (rpm, deb, pacman, docker).
- docker: layer store with per-repository deduplication and GC.
- Packaging examples: `packaging/` (configs, systemd units, PAM, nginx) and `INSTALL.md`.
- Web UI in `ui/` served by nginx at `https://<hostname>/`, repositories at `https://<name>.<hostname>/`.

Known gaps / remaining production work:
- Repository signing (InRelease/Release.gpg, repomd.xml.asc, pacman .db.sig) is not generated.
- Version ordering inside repolib uses packlib's rpm-like comparator; dpkg `~` ordering is exact only inside the deb module.
- Kerberos and PAM/SSSD paths compile and reject invalid input, but were not validated against a live KDC/SSSD.
- rpm: no LONGSIZE (>4 GB) support; built packages are unsigned with a gzip payload.
- docker: pull-only static registry, first image of multi-image archives only; legacy
  `image.tar` entries are served but not indexed (parsed on start).
- pacman: the `.db` lists only the newest version of each name (pacman semantics).
- `msi` module is the legacy stub (disabled by default, `-DREPOCTL_MODULE_MSI=ON`).

## 9. Developer prompts for extending the system

### Prompt A — create a new package type

"Using packlib, create a new package module. Implement all required symbols. Keep it stateless. Load it through packlib_module_fload and use packlib_module_symbol for sibling integration."

### Prompt B — create an arbitrary parser

"Using packlib, implement a custom parser for an arbitrary artifact format. Export the five package symbols. The parser may wrap any file type, including configuration or data artifacts."

### Prompt C — create a repository/register

"Using repolib, create a repository from loaded modules, disk packages, or arbitrary artifacts. Build dependency graphs and summaries. Render through the same module instance."

### Prompt D — create a CI/CD artifact registry

"Using repolib and a custom packlib module, version and register arbitrary build artifacts. Use repoctld to materialize them into a static filesystem layout servable by nginx."

---

## 10. Constraints checklist

- [x] packlib is only package abstraction
- [x] repolib is only repository abstraction
- [x] no second parser type
- [x] explicit symbol lookup
- [x] no static hidden state (verified with `nm`: no writable data in libraries/modules)
- [x] nginx-like configs
- [x] no state files
- [x] static filesystem output
- [x] daemon optional for downloads
- [x] REST is automation layer only
- [x] full native metadata for rpm, deb, pacman, docker
- [ ] repository signing
- [ ] production validation of Kerberos / SSSD
- [x] packaging/installation (CMake install, systemd, nginx, PAM examples)
- [x] tests (`ctest`: module integration + e2e daemon/CLI + REST)

## 11. Directory map

```text
src/
  packlib/          package abstraction (libpacklib.so)
  repolib/          repository abstraction (librepolib.so)
  common/           config parser, socket protocol, JSON (executables only)
  modules/
    common/         stateless helpers linked into modules (repoctl_mc)
    rpm/ deb/ pacman/ docker/ msi/
    README.md       module contract
  repoctld/
  repoctl/
  repoctlws/
ui/                 React web UI (npm run build -> ui/dist)
tests/
  modules/<fmt>/    module integration tests (real native tools)
  e2e/              daemon + CLI, REST gateway, UI behind nginx, client setup commands
packaging/          configs, systemd, PAM, nginx
```

## 12. Summary

The system is designed as a static-first repository generator with explicit, stateless libraries and modules. `repoctld` materializes packages and metadata into a filesystem that can be served by nginx even if the daemon is down. `repoctl` and `repoctlws` are control and automation layers, not authorities over file distribution.
