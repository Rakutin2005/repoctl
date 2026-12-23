// Bash snippets that register a repoctl repository on a client system.
// Pure functions (unit-tested in connect.test.ts).

export interface ConnectInput {
  name: string; // repository name, also the first DNS label: <name>.<host>
  format: string; // module name: rpm | deb | pacman | docker | ...
  url: string; // public base URL of the repository, ends with "/"
  attrs: Record<string, string>; // repository attributes (distribution, db_name, ...)
}

export interface ConnectOptions {
  caUrl?: string; // optional CA certificate to trust (private PKI)
  caSha256?: string; // expected SHA-256 of the CA file (hex)
  debStyle?: "deb822" | "list";
  enable?: boolean; // rpm: enabled=1/0
}

export interface Snippet {
  title: string;
  script: string;
  note?: string;
}

/** Default public URL: template from repoctlws ("https://{name}.repo.srv.int/") or <name>.<ui host>. */
export function repoUrl(name: string, template: string | null | undefined, uiHost: string): string {
  const url = template ? template.split("{name}").join(name) : `https://${name}.${uiHost}/`;
  return url.endsWith("/") ? url : `${url}/`;
}

export function hostOf(url: string): string {
  try {
    return new URL(url).host;
  } catch {
    return url.replace(/^[a-z]+:\/\//, "").replace(/\/.*$/, "");
  }
}

/** Single-quote for POSIX shells. */
export function shq(value: string): string {
  return `'${value.split("'").join(`'\\''`)}'`;
}

/** Identifiers used unquoted (file names, section names) must be boring. */
export function safeId(value: string): string {
  return value.replace(/[^A-Za-z0-9._-]/g, "-");
}

const header = "#!/usr/bin/env bash\nset -euo pipefail\n";

function caBlock(target: "rpm" | "deb" | "pacman", o: ConnectOptions): string {
  if (!o.caUrl) return "";
  const dest =
    target === "rpm"
      ? "/etc/pki/ca-trust/source/anchors/repoctl-ca.crt"
      : target === "deb"
        ? "/usr/local/share/ca-certificates/repoctl-ca.crt"
        : "/etc/ca-certificates/trust-source/anchors/repoctl-ca.crt";
  const update =
    target === "rpm"
      ? "sudo update-ca-trust"
      : target === "deb"
        ? "sudo update-ca-certificates"
        : "sudo trust extract-compat";
  const verify = o.caSha256
    ? `echo ${shq(`${o.caSha256.toLowerCase()}  /tmp/repoctl-ca.crt`)} | sha256sum -c -\n`
    : "# WARNING: verify the CA fingerprint out of band before trusting it\n";
  return (
    "# trust the repository CA\n" +
    `curl -fsSL -o /tmp/repoctl-ca.crt ${shq(o.caUrl)}\n` +
    verify +
    `sudo install -m 0644 /tmp/repoctl-ca.crt ${dest}\n` +
    `${update}\n\n`
  );
}

function rpmSnippet(i: ConnectInput, o: ConnectOptions): Snippet {
  const id = safeId(i.name);
  const script =
    header +
    caBlock("rpm", o) +
    `sudo tee /etc/yum.repos.d/${id}.repo >/dev/null <<'EOF'\n` +
    `[${id}]\n` +
    `name=${i.name} (repoctl)\n` +
    `baseurl=${i.url}\n` +
    `enabled=${o.enable === false ? 0 : 1}\n` +
    "gpgcheck=0\n" +
    "repo_gpgcheck=0\n" +
    "metadata_expire=5m\n" +
    "EOF\n" +
    `if command -v dnf >/dev/null 2>&1; then sudo dnf makecache --repo=${id}; else sudo yum makecache; fi\n`;
  return {
    title: "RHEL / Rocky / Alma / Fedora (dnf, yum)",
    script,
    note: "Метаданные не подписаны: gpgcheck=0 до включения подписи репозитория.",
  };
}

function debSnippet(i: ConnectInput, o: ConnectOptions): Snippet {
  const id = safeId(i.name);
  const suite = i.attrs.distribution || "stable";
  const comps = (i.attrs.component || "main").split(/[\s,]+/).filter(Boolean).join(" ");
  const archs = (i.attrs.architectures || "").split(/[\s,]+/).filter(Boolean);
  let body: string;
  if ((o.debStyle ?? "deb822") === "deb822") {
    body =
      `sudo tee /etc/apt/sources.list.d/${id}.sources >/dev/null <<'EOF'\n` +
      "Types: deb\n" +
      `URIs: ${i.url}\n` +
      `Suites: ${suite}\n` +
      `Components: ${comps}\n` +
      (archs.length ? `Architectures: ${archs.join(" ")}\n` : "") +
      "Trusted: yes\n" +
      "EOF\n";
  } else {
    const opts = ["trusted=yes", ...(archs.length ? [`arch=${archs.join(",")}`] : [])].join(" ");
    body =
      `echo ${shq(`deb [${opts}] ${i.url} ${suite} ${comps}`)} | ` +
      `sudo tee /etc/apt/sources.list.d/${id}.list >/dev/null\n`;
  }
  return {
    title: "Debian / Ubuntu (apt)",
    script: header + caBlock("deb", o) + body + "sudo apt-get update\n",
    note: "Release не подписан: используется Trusted: yes / [trusted=yes].",
  };
}

function pacmanSnippet(i: ConnectInput, o: ConnectOptions): Snippet {
  const db = safeId(i.attrs.db_name || i.name);
  const script =
    header +
    caBlock("pacman", o) +
    `if ! grep -q '^\\[${db}\\]' /etc/pacman.conf; then\n` +
    "sudo tee -a /etc/pacman.conf >/dev/null <<'EOF'\n" +
    "\n" +
    `[${db}]\n` +
    "SigLevel = Optional TrustAll\n" +
    `Server = ${i.url}os/$arch\n` +
    "EOF\n" +
    "fi\n" +
    "sudo pacman -Sy\n";
  return {
    title: "Arch Linux (pacman)",
    script,
    note: "База не подписана: SigLevel = Optional TrustAll.",
  };
}

function dockerSnippet(i: ConnectInput, o: ConnectOptions): Snippet {
  const host = hostOf(i.url);
  let script = header;
  if (o.caUrl) {
    script +=
      "# trust the registry CA for docker and podman\n" +
      `curl -fsSL -o /tmp/repoctl-ca.crt ${shq(o.caUrl)}\n` +
      (o.caSha256
        ? `echo ${shq(`${o.caSha256.toLowerCase()}  /tmp/repoctl-ca.crt`)} | sha256sum -c -\n`
        : "# WARNING: verify the CA fingerprint out of band before trusting it\n") +
      `for d in /etc/docker/certs.d/${host} /etc/containers/certs.d/${host}; do\n` +
      '  sudo install -D -m 0644 /tmp/repoctl-ca.crt "$d/ca.crt"\n' +
      "done\n\n";
  }
  script +=
    "# the registry is pull-only; no login is required\n" +
    `curl -fsS https://${host}/v2/_catalog\n` +
    `docker pull ${host}/<image>:<tag>\n`;
  return {
    title: "Docker / Podman",
    script,
    note: "Реестр только для чтения; загрузка образов — через repoctl upload (docker save).",
  };
}

export function connectSnippets(i: ConnectInput, o: ConnectOptions = {}): Snippet[] {
  switch (i.format) {
    case "rpm":
      return [rpmSnippet(i, o)];
    case "deb":
      return [debSnippet(i, o)];
    case "pacman":
      return [pacmanSnippet(i, o)];
    case "docker":
      return [dockerSnippet(i, o)];
    default:
      return [
        {
          title: `${i.format}`,
          script: `# no client recipe for format "${i.format}"\n# repository URL: ${i.url}\n`,
        },
      ];
  }
}

/** Command that installs one package from the repository. */
export function installCommand(format: string, url: string, name: string, version?: string): string {
  switch (format) {
    case "rpm":
      return `sudo dnf install ${shq(version ? `${name}-${version}` : name)}`;
    case "deb":
      return `sudo apt-get install ${shq(version ? `${name}=${version}` : name)}`;
    case "pacman":
      return `sudo pacman -S ${shq(name)}`;
    case "docker":
      return `docker pull ${hostOf(url)}/${name}:${version ?? "latest"}`;
    default:
      return `# ${url}`;
  }
}
