// Thin client for the repoctlws REST API (/api/v1). Every call maps to one
// repoctld command; the UI never talks to the daemon socket directly.

export type Role = "admin" | "maintainer" | "reader";

export interface Credentials {
  kind: "basic" | "bearer";
  user?: string;
  secret: string;
}

export interface Whoami {
  user: string;
  method: string;
  roles: string[];
  groups: string[];
}

export interface RepoSummary {
  name: string;
  format: string;
  path: string;
  packages: string; // distinct package names
  versions: string; // stored versions (files)
  state: string; // loading | ready | error
  groups: string; // package groups (meta + semantic)
}

/** One package = one name; versions are listed with api.list(repo, name). */
export interface NameRow {
  name: string;
  versions: string;
  latest: string;
  latest_dir: string;
  arch: string;
  enabled: string;
  disabled: string;
  aliases: string;
  summary: string;
  groups: string; // space separated group ids
}

export interface GroupRow {
  id: string;
  type: "meta" | "semantic";
  name: string;
  version: string;
  size: string;
  present: string;
  packages: string; // space separated member names
  missing: string;
  description: string;
  editable: string; // yes | no
}

export interface GroupFields {
  type?: "meta" | "semantic";
  name?: string;
  description?: string;
  version?: string;
  packages?: string[];
  add?: string[];
  remove?: string[];
}

export interface UsageRow {
  repository: string;
  path: string;
  bytes: string;
  packages: string;
  metadata: string;
  staging: string;
  files: string;
}

export interface Usage {
  used: number;
  size: number;
  free: number;
  avail: number;
  repos: UsageRow[];
}

export interface NamesPage {
  rows: NameRow[];
  total: number;
}

export interface MigrateRow {
  name: string;
  version: string;
  file: string;
  from: string;
  to: string;
  state: string;
  message: string;
}

export interface JobRow {
  id: string;
  kind: string;
  repository: string;
  state: string; // queued | running | done | failed
  peer: string;
  created: string;
  started: string;
  finished: string;
  duration_ms: string;
  target: string;
  code: string;
  message: string;
}

export interface ListRow {
  name: string;
  version: string;
  arch: string;
  state: string; // enabled | disabled | invalid | alias:<version>
  file: string;
}

export interface FileRow {
  type: string;
  mode: string;
  path: string;
  target: string;
}

export interface DepRow {
  kind: string;
  dependency: string;
  provider: string;
}

export interface SearchRow {
  repository: string;
  name: string;
  version: string;
  arch: string;
  summary: string;
}

export type KV = Record<string, string | string[]>;

export class ApiError extends Error {
  constructor(
    public status: number,
    public code: string,
    message: string,
  ) {
    super(message);
  }
}

interface Envelope<T> {
  ok: boolean;
  message?: string;
  data?: T;
  text?: string;
  error?: string;
}

const STORAGE_KEY = "repoctl.credentials";

export function loadCredentials(): Credentials | null {
  try {
    const raw = sessionStorage.getItem(STORAGE_KEY);
    return raw ? (JSON.parse(raw) as Credentials) : null;
  } catch {
    return null;
  }
}

export function saveCredentials(c: Credentials | null): void {
  if (c) sessionStorage.setItem(STORAGE_KEY, JSON.stringify(c));
  else sessionStorage.removeItem(STORAGE_KEY);
}

function utf8Base64(text: string): string {
  const bytes = new TextEncoder().encode(text);
  let bin = "";
  bytes.forEach((b) => (bin += String.fromCharCode(b)));
  return btoa(bin);
}

export function authHeader(c: Credentials): string {
  return c.kind === "basic"
    ? `Basic ${utf8Base64(`${c.user ?? ""}:${c.secret}`)}`
    : `Bearer ${c.secret}`;
}

export const enc = (s: string) => encodeURIComponent(s);

export class Api {
  constructor(
    private creds: Credentials,
    private onUnauthorized: () => void,
    private base = "/api/v1",
  ) {}

  private headers(extra?: Record<string, string>): Record<string, string> {
    return {
      Authorization: authHeader(this.creds),
      // tells repoctlws not to send a Basic challenge (no browser popup)
      "X-Requested-With": "XMLHttpRequest",
      ...extra,
    };
  }

  async raw(method: string, path: string, body?: BodyInit, ctype?: string): Promise<Response> {
    const res = await fetch(this.base + path, {
      method,
      headers: this.headers(ctype ? { "Content-Type": ctype } : undefined),
      body,
    });
    if (res.status === 401) this.onUnauthorized();
    return res;
  }

  async call<T>(method: string, path: string, body?: BodyInit, ctype?: string): Promise<Envelope<T>> {
    const res = await this.raw(method, path, body, ctype);
    let env: Envelope<T>;
    try {
      env = (await res.json()) as Envelope<T>;
    } catch {
      throw new ApiError(res.status, "EIO", `HTTP ${res.status}`);
    }
    if (!res.ok || !env.ok) {
      throw new ApiError(res.status, env.error ?? "EIO", env.message ?? `HTTP ${res.status}`);
    }
    return env;
  }

  async text(path: string): Promise<string> {
    const res = await this.raw("GET", path);
    if (!res.ok) {
      let msg = `HTTP ${res.status}`;
      try {
        msg = ((await res.json()) as Envelope<unknown>).message ?? msg;
      } catch {
        /* plain text error */
      }
      throw new ApiError(res.status, "EIO", msg);
    }
    return res.text();
  }

  // ---- daemon -------------------------------------------------------
  whoami = async () => (await this.call<Whoami>("GET", "/whoami")).data!;
  config = async () =>
    (await this.call<{ version: string; repo_url: string | null }>("GET", "/config")).data!;
  ping = async () => (await this.call<never>("GET", "/ping")).message ?? "";
  /** Answered by the daemon's main thread even while workers are busy. */
  status = async () => (await this.call<KV>("GET", "/status")).data ?? {};
  jobs = async (repo?: string) =>
    (await this.call<JobRow[]>("GET", `/jobs${repo ? `?repo=${enc(repo)}` : ""}`)).data ?? [];
  job = async (id: string, wait = false) =>
    (await this.call<KV>("GET", `/jobs/${enc(id)}${wait ? "?wait=1" : ""}`)).data ?? {};
  info = async () => (await this.call<KV>("GET", "/info")).data ?? {};
  reload = async () => (await this.call<never>("POST", "/reload")).message;
  renderAll = async () => (await this.call<never>("POST", "/render")).message;

  // ---- repositories -------------------------------------------------
  repos = async () => (await this.call<RepoSummary[]>("GET", "/repos")).data ?? [];
  repo = async (r: string) => (await this.call<KV>("GET", `/repos/${enc(r)}`)).data ?? {};
  createRepo = async (name: string, format: string, attrs: Record<string, string>) =>
    (
      await this.call<never>(
        "POST",
        "/repos",
        JSON.stringify({ name, format, attrs }),
        "application/json",
      )
    ).message;
  deleteRepo = async (r: string, purge: boolean) =>
    (await this.call<never>("DELETE", `/repos/${enc(r)}${purge ? "?purge=1" : ""}`)).message;
  render = async (r: string) => (await this.call<never>("POST", `/repos/${enc(r)}/render`)).message;
  /** Re-derive the records now: metadata (fast), auto, pool (parse every file). */
  load = async (r: string, mode: "auto" | "metadata" | "pool" = "auto") =>
    (await this.call<never>("POST", `/repos/${enc(r)}/load?mode=${mode}`)).message;
  graph = (r: string, format: "dot" | "text") => this.text(`/repos/${enc(r)}/graph?format=${format}`);
  summary = (r: string) => this.text(`/repos/${enc(r)}/summary`);

  // ---- groups and disk usage ----------------------------------------------
  groups = async (r: string) => (await this.call<GroupRow[]>("GET", `/repos/${enc(r)}/groups`)).data ?? [];
  setGroup = async (r: string, id: string, f: GroupFields) =>
    (await this.call<KV>("PUT", `/repos/${enc(r)}/groups/${enc(id)}`, JSON.stringify(f), "application/json"))
      .message;
  deleteGroup = async (r: string, id: string) =>
    (await this.call<never>("DELETE", `/repos/${enc(r)}/groups/${enc(id)}`)).message;
  usage = async (r?: string): Promise<Usage> => {
    const env = await this.call<UsageRow[]>("GET", r ? `/repos/${enc(r)}/usage` : "/usage");
    const num = (k: string) => Number(new RegExp(`${k}=(\\d+)`).exec(env.message ?? "")?.[1] ?? 0);
    return { used: num("used"), size: num("size"), free: num("free"), avail: num("avail"), repos: env.data ?? [] };
  };

  // ---- packages -----------------------------------------------------
  /** Package names (one row per name), filtered by a glob and paginated. */
  names = async (r: string, q = "", offset = 0, limit = 0, group = ""): Promise<NamesPage> => {
    const env = await this.call<NameRow[]>(
      "GET",
      `/repos/${enc(r)}/packages?offset=${offset}&limit=${limit}${q ? `&q=${enc(q)}` : ""}` +
        `${group ? `&group=${enc(group)}` : ""}`,
    );
    const m = /total=(\d+)/.exec(env.message ?? "");
    const rows = env.data ?? [];
    return { rows, total: m ? Number(m[1]) : rows.length };
  };
  /** Stored versions of one name, or every stored file of the repository. */
  list = async (r: string, name?: string) =>
    (
      await this.call<ListRow[]>(
        "GET",
        name ? `/repos/${enc(r)}/packages/${enc(name)}` : `/repos/${enc(r)}/files`,
      )
    ).data ?? [];
  show = async (r: string, name: string, version: string) =>
    (await this.call<KV>("GET", `/repos/${enc(r)}/packages/${enc(name)}/${enc(version)}`)).data ?? {};
  files = async (r: string, name: string, version: string) =>
    (await this.call<FileRow[]>("GET", `/repos/${enc(r)}/packages/${enc(name)}/${enc(version)}/files`))
      .data ?? [];
  deps = async (r: string, name: string, version: string) =>
    (await this.call<DepRow[]>("GET", `/repos/${enc(r)}/packages/${enc(name)}/${enc(version)}/deps`))
      .data ?? [];
  rdeps = async (r: string, name: string) =>
    (await this.call<{ dependent: string }[]>("GET", `/repos/${enc(r)}/packages/${enc(name)}/rdeps`))
      .data ?? [];
  nextVersion = async (r: string, name: string, part: string) =>
    (
      await this.call<KV>(
        "GET",
        `/repos/${enc(r)}/packages/${enc(name)}/next-version?part=${enc(part)}`,
      )
    ).message ?? "";
  setEnabled = async (r: string, name: string, version: string, enabled: boolean) =>
    (
      await this.call<never>(
        "POST",
        `/repos/${enc(r)}/packages/${enc(name)}/${enc(version)}/${enabled ? "enable" : "disable"}`,
      )
    ).message;
  deleteVersion = async (r: string, name: string, version?: string) =>
    (
      await this.call<never>(
        "DELETE",
        `/repos/${enc(r)}/packages/${enc(name)}${version ? `/${enc(version)}` : ""}`,
      )
    ).message;
  alias = async (r: string, name: string, alias: string, version: string) =>
    (
      await this.call<never>(
        "PUT",
        `/repos/${enc(r)}/packages/${enc(name)}/aliases/${enc(alias)}?version=${enc(version)}`,
      )
    ).message;
  unalias = async (r: string, name: string, alias: string) =>
    (await this.call<never>("DELETE", `/repos/${enc(r)}/packages/${enc(name)}/aliases/${enc(alias)}`))
      .message;
  /** Rewrite package metadata (PATCH -> EDIT); relation lists are arrays of "name [op ver]". */
  edit = async (r: string, name: string, version: string, fields: Record<string, string | string[]>) =>
    (
      await this.call<KV>(
        "PATCH",
        `/repos/${enc(r)}/packages/${enc(name)}/${enc(version)}`,
        JSON.stringify(fields),
        "application/json",
      )
    ).data ?? {};
  /** Copy (move: and delete from the source) versions into another repository of the same format. */
  migrate = async (r: string, name: string, to: string, opts: { version?: string; move?: boolean; force?: boolean }) =>
    (
      await this.call<MigrateRow[]>(
        "POST",
        `/repos/${enc(r)}/packages/${enc(name)}/migrate?to=${enc(to)}` +
          `${opts.version ? `&version=${enc(opts.version)}` : ""}` +
          `&move=${opts.move ? 1 : 0}&force=${opts.force ? 1 : 0}`,
      )
    ).data ?? [];
  search = async (q: string, repo?: string) =>
    (
      await this.call<SearchRow[]>(
        "GET",
        `/search?q=${enc(q)}${repo ? `&repo=${enc(repo)}` : ""}`,
      )
    ).data ?? [];

  /** Streamed upload with progress (XHR exposes upload progress, fetch does not). */
  upload(
    repo: string,
    file: File,
    force: boolean,
    onProgress: (fraction: number) => void,
    async = false,
  ): { promise: Promise<KV>; abort: () => void } {
    const xhr = new XMLHttpRequest();
    const promise = new Promise<KV>((resolve, reject) => {
      xhr.open(
        "PUT",
        `${this.base}/repos/${enc(repo)}/packages/${enc(file.name)}?force=${force ? 1 : 0}&async=${async ? 1 : 0}`,
      );
      Object.entries(this.headers({ "Content-Type": "application/octet-stream" })).forEach(([k, v]) =>
        xhr.setRequestHeader(k, v),
      );
      xhr.upload.onprogress = (e) => e.lengthComputable && onProgress(e.loaded / e.total);
      xhr.onerror = () => reject(new ApiError(0, "EIO", "network error"));
      xhr.onabort = () => reject(new ApiError(0, "EABORT", "cancelled"));
      xhr.onload = () => {
        let env: Envelope<KV> = { ok: false };
        try {
          env = JSON.parse(xhr.responseText) as Envelope<KV>;
        } catch {
          /* non-JSON error page (proxy) */
        }
        if (xhr.status === 401) this.onUnauthorized();
        if (xhr.status >= 200 && xhr.status < 300 && env.ok) resolve(env.data ?? {});
        else reject(new ApiError(xhr.status, env.error ?? "EIO", env.message ?? `HTTP ${xhr.status}`));
      };
      xhr.send(file);
    });
    return { promise, abort: () => xhr.abort() };
  }
}

/** Value of a key/value response as a list (repeated keys arrive as arrays). */
export function many(kv: KV, key: string): string[] {
  const v = kv[key];
  return v === undefined ? [] : Array.isArray(v) ? v : [v];
}

export function one(kv: KV, key: string): string {
  const v = kv[key];
  return v === undefined ? "" : Array.isArray(v) ? (v[0] ?? "") : v;
}

export function hasRole(who: Whoami | null, role: Role): boolean {
  if (!who) return false;
  if (who.roles.includes("admin")) return true;
  if (role === "maintainer") return who.roles.includes("maintainer");
  return role === "reader";
}
