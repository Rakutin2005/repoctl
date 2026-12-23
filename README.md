# repoctl

Static repository filesystem and metadata generator for rpm, deb, pacman and
Docker/OCI images. `repoctld` writes packages and native metadata into a plain
directory tree; nginx serves it. If the daemon stops, downloads keep working.

* `libpacklib` -- package abstraction; `librepolib` -- repository abstraction
* `src/modules/{rpm,deb,pacman,docker}` -- format modules (contract: `src/modules/README.md`)
* `repoctld` -- UNIX-socket daemon; `repoctl` -- CLI + local package tool;
  `repoctlws` -- REST gateway with Basic/PAM/SSSD, OAuth JWT, Kerberos, RBAC, ACL
* `ui/` -- React web UI (management, upload, browsing, client setup commands)

Layout: repositories live in `/var/lib/repoctl/repos/<name>/` and are served as
`https://<name>.<hostname>/`; the UI and REST API are at `https://<hostname>/`.

Installation: **`INSTALL.md`**. Specification and status: `AGENTS.md`.

Changes per version: [CHANGELOG.md](CHANGELOG.md).

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
(cd ui && npm ci && npm run build)
ctest --test-dir build --output-on-failure      # needs rpmbuild, dpkg-deb/apt, zstd, docker, nginx
sudo cmake --install build
```

Dependencies: libarchive, zlib, OpenSSL (libcrypto), expat, libcrypt, PAM,
MIT krb5 GSSAPI (`-DREPOCTL_WITH_PAM=OFF` / `-DREPOCTL_WITH_KERBEROS=OFF` to drop).

## Quick start

```sh
repoctld -c /etc/repoctl/repoctld.conf &
repoctl upload bookworm ./tool_1.0-1_amd64.deb
repoctl list bookworm                       # one row per package name, with version counts
repoctl upload --async bookworm ./b.deb     # returns a job id; `repoctl job <id> --wait`
repoctl status                              # answered by the main thread, shows the job queue
repoctl alias bookworm tool stable 1.0-1
repoctl increment bookworm tool              # next version for CI
repoctl inspect ./something.rpm              # local, no daemon
repoctl render-local rpm ./myrepo            # createrepo equivalent (incremental; --full to redo)
repoctl build pacman ./stage -o x.pkg.tar.zst --name x --version 1.0-1 --arch x86_64

curl -u ci:secret -T tool_1.0-2_amd64.deb https://repo.srv.int/api/v1/repos/bookworm/packages/
```

Client configuration (the UI generates these as ready bash commands):

```text
rpm:    baseurl=https://el9.repo.srv.int/                       (gpgcheck=0 until signing)
deb:    deb [trusted=yes] https://bookworm.repo.srv.int/ bookworm main
pacman: Server = https://internal.repo.srv.int/os/$arch          (SigLevel = Optional TrustAll)
docker: docker pull images.repo.srv.int/<image>:<tag>
```
