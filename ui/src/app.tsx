import { createContext, useCallback, useContext, useEffect, useMemo, useState } from "react";
import type { ReactNode } from "react";
import { Api, ApiError, hasRole } from "./api";
import type { Credentials, Role, Whoami } from "./api";
import { repoUrl } from "./connect";

// ---------------------------------------------------------------- routing

export interface Route {
  path: string[];
  query: URLSearchParams;
}

function parseHash(): Route {
  const raw = window.location.hash.replace(/^#/, "") || "/";
  const [p = "/", q = ""] = raw.split("?");
  return {
    path: p.split("/").filter(Boolean).map((s) => decodeURIComponent(s)),
    query: new URLSearchParams(q),
  };
}

export function useRoute(): Route {
  const [route, setRoute] = useState(parseHash);
  useEffect(() => {
    const on = () => setRoute(parseHash());
    window.addEventListener("hashchange", on);
    return () => window.removeEventListener("hashchange", on);
  }, []);
  return route;
}

export function href(...parts: string[]): string {
  return `#/${parts.map((p) => encodeURIComponent(p)).join("/")}`;
}

export function navigate(to: string): void {
  window.location.hash = to.replace(/^#/, "");
}

// ---------------------------------------------------------------- toasts

export interface Toast {
  id: number;
  kind: "ok" | "error" | "info";
  text: string;
}

// ---------------------------------------------------------------- context

export interface AppState {
  api: Api;
  who: Whoami;
  repoUrlTemplate: string | null;
  can: (role: Role) => boolean;
  urlFor: (repo: string) => string;
  notify: (kind: Toast["kind"], text: string) => void;
  fail: (e: unknown) => void;
  logout: () => void;
  /** bump to make every page reload its data */
  epoch: number;
  refresh: () => void;
}

const Ctx = createContext<AppState | null>(null);

export function useApp(): AppState {
  const v = useContext(Ctx);
  if (!v) throw new Error("useApp outside provider");
  return v;
}

export function errorText(e: unknown): string {
  if (e instanceof ApiError) {
    if (e.status === 403) return `Недостаточно прав: ${e.message}`;
    return `${e.message}${e.code && e.code !== "EIO" ? ` (${e.code})` : ""}`;
  }
  return e instanceof Error ? e.message : String(e);
}

export function AppProvider(props: {
  creds: Credentials;
  who: Whoami;
  repoUrlTemplate: string | null;
  onLogout: () => void;
  children: ReactNode;
}) {
  const [toasts, setToasts] = useState<Toast[]>([]);
  const [epoch, setEpoch] = useState(0);
  const notify = useCallback((kind: Toast["kind"], text: string) => {
    const id = Date.now() + Math.random();
    setToasts((t) => [...t, { id, kind, text }]);
    window.setTimeout(() => setToasts((t) => t.filter((x) => x.id !== id)), kind === "error" ? 8000 : 4000);
  }, []);
  const api = useMemo(() => new Api(props.creds, props.onLogout), [props.creds, props.onLogout]);
  const state = useMemo<AppState>(
    () => ({
      api,
      who: props.who,
      repoUrlTemplate: props.repoUrlTemplate,
      can: (role) => hasRole(props.who, role),
      urlFor: (repo) => repoUrl(repo, props.repoUrlTemplate, window.location.hostname),
      notify,
      fail: (e) => notify("error", errorText(e)),
      logout: props.onLogout,
      epoch,
      refresh: () => setEpoch((n) => n + 1),
    }),
    [api, props.who, props.repoUrlTemplate, props.onLogout, notify, epoch],
  );
  return (
    <Ctx.Provider value={state}>
      {props.children}
      <div className="toasts" role="status" aria-live="polite">
        {toasts.map((t) => (
          <div key={t.id} className={`toast toast-${t.kind}`} onClick={() => setToasts((x) => x.filter((y) => y.id !== t.id))}>
            {t.text}
          </div>
        ))}
      </div>
    </Ctx.Provider>
  );
}

// ---------------------------------------------------------------- data hook

export interface Async<T> {
  data: T | undefined;
  error: unknown;
  loading: boolean;
  reload: () => void;
}

/** Load data for a page; reruns when deps or the global epoch change. */
export function useAsync<T>(load: () => Promise<T>, deps: unknown[], intervalMs?: number): Async<T> {
  const { epoch } = useApp();
  const [data, setData] = useState<T>();
  const [error, setError] = useState<unknown>();
  const [loading, setLoading] = useState(true);
  const [tick, setTick] = useState(0);
  useEffect(() => {
    let alive = true;
    setLoading(true);
    load()
      .then((d) => {
        if (alive) {
          setData(d);
          setError(undefined);
        }
      })
      .catch((e) => alive && setError(e))
      .finally(() => alive && setLoading(false));
    return () => {
      alive = false;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [...deps, epoch, tick]);
  useEffect(() => {
    if (!intervalMs) return;
    const t = window.setInterval(() => setTick((n) => n + 1), intervalMs);
    return () => window.clearInterval(t);
  }, [intervalMs]);
  return { data, error, loading, reload: () => setTick((n) => n + 1) };
}
