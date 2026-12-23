# repoctl UI

React + TypeScript single-page application for repoctld, served as static
files by nginx at `https://<hostname>/`. It talks only to the repoctlws REST
API (`/api/v1`, proxied by nginx) and never to the daemon socket.

Features: dashboard and daemon health, repositories (create with module
presets / delete), packages (versions, enable/disable, delete, aliases,
next version), drag-and-drop upload with progress, dependency graph, files,
relations, global search, and a generator of bash commands that register a
repository on a client (dnf/yum, apt, pacman, docker/podman; optional
private CA with fingerprint check).

```sh
npm ci
npm run build          # -> dist/  (install: /usr/share/repoctl/ui)
npm test               # unit tests of the command generator
REPOCTLWS_URL=http://127.0.0.1:8080 npm run dev   # dev server with /api proxy
```

The public address of a repository comes from `repo_url` in
`repoctlws.conf` (`https://{name}.repo.srv.int/`); without it the UI uses
`https://<name>.<UI host>/`. Credentials are kept in `sessionStorage` only.
Roles (admin / maintainer / reader) hide actions the user cannot perform;
the gateway enforces them anyway.
