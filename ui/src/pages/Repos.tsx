import { useState } from "react";
import { many } from "../api";
import { href, navigate, useApp, useAsync } from "../app";
import { Loaded, Modal, formatBadge } from "../components";

/** Attributes understood by the bundled modules (see src/modules/README.md). */
export const PRESETS: Record<string, { key: string; label: string; placeholder: string; def?: string }[]> = {
  rpm: [{ key: "changelog_limit", label: "Записей changelog", placeholder: "10" }],
  deb: [
    { key: "distribution", label: "Дистрибутив (Suite)", placeholder: "bookworm", def: "stable" },
    { key: "component", label: "Компонент", placeholder: "main", def: "main" },
    { key: "architectures", label: "Архитектуры", placeholder: "amd64 arm64", def: "amd64" },
    { key: "origin", label: "Origin", placeholder: "Example Org" },
    { key: "label", label: "Label", placeholder: "Example" },
    { key: "description", label: "Описание", placeholder: "Internal packages" },
  ],
  pacman: [
    { key: "db_name", label: "Имя базы", placeholder: "= имени репозитория" },
    { key: "architectures", label: "Архитектуры", placeholder: "x86_64", def: "x86_64" },
  ],
  docker: [],
};

const DNS_LABEL = /^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?$/;

function CreateRepo({ modules, onClose }: { modules: string[]; onClose: () => void }) {
  const { api, notify, fail, refresh, urlFor } = useApp();
  const [name, setName] = useState("");
  const [format, setFormat] = useState(modules[0] ?? "rpm");
  const [attrs, setAttrs] = useState<Record<string, string>>({});
  const [extra, setExtra] = useState<[string, string][]>([]);
  const [busy, setBusy] = useState(false);
  const preset = PRESETS[format] ?? [];
  const nameOk = DNS_LABEL.test(name);

  const submit = async () => {
    const all: Record<string, string> = {};
    preset.forEach((p) => {
      const v = (attrs[p.key] ?? p.def ?? "").trim();
      if (v) all[p.key] = v;
    });
    extra.forEach(([k, v]) => k.trim() && v.trim() && (all[k.trim()] = v.trim()));
    setBusy(true);
    try {
      await api.createRepo(name, format, all);
      notify("ok", `Репозиторий ${name} создан`);
      refresh();
      onClose();
      navigate(href("repos", name, "connect"));
    } catch (e) {
      fail(e);
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal
      title="Новый репозиторий"
      onClose={onClose}
      footer={
        <>
          <button className="btn" onClick={onClose}>Отмена</button>
          <button className="btn btn-primary" disabled={!nameOk || busy} onClick={submit}>
            Создать
          </button>
        </>
      }
    >
      <div className="form">
        <label>
          Имя (DNS-метка)
          <input value={name} onChange={(e) => setName(e.target.value.toLowerCase())} placeholder="el9" autoFocus />
        </label>
        {name && !nameOk && <p className="error-text">Только a-z, 0-9 и «-»: имя станет поддоменом.</p>}
        {nameOk && (
          <p className="hint">
            Адрес: <code>{urlFor(name)}</code>, каталог: <code>/var/lib/repoctl/repos/{name}</code>
          </p>
        )}
        <label>
          Формат
          <select value={format} onChange={(e) => setFormat(e.target.value)}>
            {modules.map((m) => (
              <option key={m}>{m}</option>
            ))}
          </select>
        </label>
        {preset.map((p) => (
          <label key={p.key}>
            {p.label} <code className="muted">{p.key}</code>
            <input
              value={attrs[p.key] ?? p.def ?? ""}
              placeholder={p.placeholder}
              onChange={(e) => setAttrs({ ...attrs, [p.key]: e.target.value })}
            />
          </label>
        ))}
        <div className="extra-attrs">
          <span className="muted">Дополнительные атрибуты</span>
          {extra.map(([k, v], i) => (
            <div className="row" key={i}>
              <input
                placeholder="ключ"
                value={k}
                onChange={(e) => setExtra(extra.map((x, j) => (j === i ? [e.target.value, x[1]] : x)))}
              />
              <input
                placeholder="значение"
                value={v}
                onChange={(e) => setExtra(extra.map((x, j) => (j === i ? [x[0], e.target.value] : x)))}
              />
              <button className="btn btn-ghost" onClick={() => setExtra(extra.filter((_, j) => j !== i))}>✕</button>
            </div>
          ))}
          <button className="btn btn-small" onClick={() => setExtra([...extra, ["", ""]])}>+ атрибут</button>
        </div>
        <p className="hint">
          Конфигурация будет записана в <code>repos.d/{name || "<имя>"}.conf</code> (nginx-стиль) и применена сразу.
        </p>
      </div>
    </Modal>
  );
}

export default function Repos() {
  const { api, can, urlFor } = useApp();
  const repos = useAsync(() => api.repos(), []);
  const info = useAsync(() => api.info(), []);
  const [creating, setCreating] = useState(false);
  const [filter, setFilter] = useState("");

  return (
    <div className="page">
      <div className="page-head">
        <h2>Репозитории</h2>
        <div className="actions">
          <input className="filter" placeholder="Фильтр…" value={filter} onChange={(e) => setFilter(e.target.value)} />
          {can("admin") && (
            <button className="btn btn-primary" onClick={() => setCreating(true)}>
              + Репозиторий
            </button>
          )}
        </div>
      </div>
      <Loaded {...repos}>
        {(list) => (
          <div className="cards">
            {list
              .filter((r) => !filter || r.name.includes(filter) || r.format.includes(filter))
              .map((r) => (
                <a className="card repo-card" key={r.name} href={href("repos", r.name)}>
                  <div className="repo-card-head">
                    <strong>{r.name}</strong>
                    {formatBadge(r.format)}
                  </div>
                  <div className="muted small">{urlFor(r.name)}</div>
                  <div className="repo-card-foot">
                    <span>{r.packages} пакетов · {r.groups ?? 0} групп</span>
                    <span className="muted small mono">{r.path}</span>
                  </div>
                </a>
              ))}
          </div>
        )}
      </Loaded>
      {creating && info.data && <CreateRepo modules={many(info.data, "module")} onClose={() => setCreating(false)} />}
    </div>
  );
}
