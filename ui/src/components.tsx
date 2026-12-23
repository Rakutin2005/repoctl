import { useState } from "react";
import type { ReactNode } from "react";
import { errorText, useApp } from "./app";

export function Spinner() {
  return <span className="spinner" aria-label="загрузка" />;
}

export function ErrorBox({ error }: { error: unknown }) {
  return <div className="error-box">{errorText(error)}</div>;
}

/** Standard loading/error wrapper. */
export function Loaded<T>(props: {
  data: T | undefined;
  error: unknown;
  loading: boolean;
  children: (d: T) => ReactNode;
}) {
  if (props.error) return <ErrorBox error={props.error} />;
  if (props.data === undefined) return <div className="muted pad"><Spinner /> Загрузка…</div>;
  return <>{props.children(props.data)}</>;
}

export function Badge({ kind, children }: { kind?: string; children: ReactNode }) {
  return <span className={`badge badge-${kind ?? "default"}`}>{children}</span>;
}

export function stateBadge(state: string) {
  if (state === "enabled") return <Badge kind="ok">активен</Badge>;
  if (state === "disabled") return <Badge kind="warn">отключён</Badge>;
  if (state === "invalid") return <Badge kind="error">не распознан</Badge>;
  return <Badge>{state}</Badge>;
}

/** State of a repository (REPOS) or of a repoctld job (JOBS). */
export function workBadge(state: string) {
  if (state === "ready" || state === "done" || state === "running") return <Badge kind="ok">{state}</Badge>;
  if (state === "loading" || state === "queued" || state.includes("busy")) return <Badge kind="warn">{state}</Badge>;
  if (state === "error" || state === "failed") return <Badge kind="error">{state}</Badge>;
  return <Badge>{state}</Badge>;
}

export function formatBadge(format: string) {
  return <Badge kind={`fmt-${format}`}>{format}</Badge>;
}

export function CopyBlock({ text, label }: { text: string; label?: string }) {
  const { notify } = useApp();
  const copy = async () => {
    try {
      await navigator.clipboard.writeText(text);
      notify("ok", "Скопировано в буфер обмена");
    } catch {
      notify("error", "Буфер обмена недоступен (нужен HTTPS) — выделите текст вручную");
    }
  };
  return (
    <div className="copy-block">
      <div className="copy-head">
        <span className="muted">{label ?? "bash"}</span>
        <button className="btn btn-small" onClick={copy}>Копировать</button>
      </div>
      <pre>{text}</pre>
    </div>
  );
}

export function Modal(props: { title: string; onClose: () => void; children: ReactNode; footer?: ReactNode }) {
  return (
    <div className="modal-backdrop" onMouseDown={(e) => e.target === e.currentTarget && props.onClose()}>
      <div className="modal" role="dialog" aria-modal="true" aria-label={props.title}>
        <div className="modal-head">
          <h3>{props.title}</h3>
          <button className="btn btn-ghost" onClick={props.onClose} aria-label="закрыть">✕</button>
        </div>
        <div className="modal-body">{props.children}</div>
        {props.footer && <div className="modal-foot">{props.footer}</div>}
      </div>
    </div>
  );
}

/** Button that asks for confirmation and shows progress while `run` executes. */
export function ActionButton(props: {
  label: string;
  run: () => Promise<unknown>;
  confirm?: string;
  danger?: boolean;
  small?: boolean;
  disabled?: boolean;
  title?: string;
  done?: string;
}) {
  const { notify, fail, refresh } = useApp();
  const [busy, setBusy] = useState(false);
  const [asking, setAsking] = useState(false);
  const exec = async () => {
    setAsking(false);
    setBusy(true);
    try {
      const r = await props.run();
      notify("ok", props.done ?? (typeof r === "string" && r ? r : "Готово"));
      refresh();
    } catch (e) {
      fail(e);
    } finally {
      setBusy(false);
    }
  };
  const cls = `btn${props.danger ? " btn-danger" : ""}${props.small ? " btn-small" : ""}`;
  return (
    <>
      <button
        className={cls}
        disabled={busy || props.disabled}
        title={props.title}
        onClick={() => (props.confirm ? setAsking(true) : exec())}
      >
        {busy ? <Spinner /> : props.label}
      </button>
      {asking && (
        <Modal
          title="Подтверждение"
          onClose={() => setAsking(false)}
          footer={
            <>
              <button className="btn" onClick={() => setAsking(false)}>Отмена</button>
              <button className={`btn ${props.danger ? "btn-danger" : "btn-primary"}`} onClick={exec}>
                {props.label}
              </button>
            </>
          }
        >
          <p>{props.confirm}</p>
        </Modal>
      )}
    </>
  );
}

export function Tabs(props: { tabs: [string, string][]; active: string; hrefFor: (id: string) => string }) {
  return (
    <nav className="tabs">
      {props.tabs.map(([id, label]) => (
        <a key={id} href={props.hrefFor(id)} className={id === props.active ? "tab active" : "tab"}>
          {label}
        </a>
      ))}
    </nav>
  );
}

export function KeyValue({ rows }: { rows: [string, ReactNode][] }) {
  return (
    <table className="kv">
      <tbody>
        {rows.map(([k, v]) => (
          <tr key={k}>
            <th>{k}</th>
            <td>{v === "" || v === undefined ? <span className="muted">—</span> : v}</td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

export function humanSize(bytes: number): string {
  if (!Number.isFinite(bytes)) return "";
  const u = ["B", "KiB", "MiB", "GiB", "TiB"];
  let i = 0;
  let v = bytes;
  while (v >= 1024 && i < u.length - 1) {
    v /= 1024;
    i++;
  }
  return `${v.toFixed(i ? 1 : 0)} ${u[i]}`;
}

export function Empty({ children }: { children: ReactNode }) {
  return <div className="empty">{children}</div>;
}
