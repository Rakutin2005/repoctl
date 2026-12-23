import { useRef, useState } from "react";
import type { DragEvent, ReactNode } from "react";
import { one } from "../api";
import type { KV } from "../api";
import { errorText, href, navigate, useApp, useAsync, useRoute } from "../app";
import { connectSnippets } from "../connect";
import type { ConnectOptions } from "../connect";
import {
  ActionButton,
  CopyBlock,
  Empty,
  KeyValue,
  Loaded,
  Tabs,
  formatBadge,
  humanSize,
  stateBadge,
} from "../components";
import Graph from "./Graph";
import Groups from "./Groups";
import { RepoPublish } from "./Publish";

// ---------------------------------------------------------------- packages

const PAGE = 50;

/** Versions of one package name, loaded only when the row is expanded. */
function Versions({ repo, name }: { repo: string; name: string }) {
  const { api, can } = useApp();
  const rows = useAsync(() => api.list(repo, name), [repo, name]);
  return (
    <Loaded {...rows}>
      {(list) => {
        const versions = list.filter((v) => !v.state.startsWith("alias:"));
        const aliases = list.filter((v) => v.state.startsWith("alias:"));
        return (
          <table className="grid inner">
            <tbody>
              {versions.map((v) => (
                <tr key={v.file}>
                  <td className="mono">
                    <a href={href("repos", repo, "p", name, v.version)}>{v.version}</a>
                  </td>
                  <td>{v.arch}</td>
                  <td>{stateBadge(v.state)}</td>
                  <td>
                    {aliases
                      .filter((a) => a.state.slice(6) === v.version)
                      .map((a) => (
                        <span key={a.version} className="chip">
                          {a.version}
                        </span>
                      ))}
                  </td>
                  <td className="mono small muted">{v.file}</td>
                  <td className="right nowrap">
                    {can("maintainer") && v.state !== "invalid" && (
                      <ActionButton
                        small
                        label={v.state === "disabled" ? "Включить" : "Отключить"}
                        run={() => api.setEnabled(repo, name, v.version, v.state === "disabled")}
                      />
                    )}{" "}
                    {can("admin") && (
                      <ActionButton
                        small
                        danger
                        label="Удалить"
                        confirm={`Удалить ${name} ${v.version} с диска? Это необратимо.`}
                        run={() => api.deleteVersion(repo, name, v.version)}
                      />
                    )}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        );
      }}
    </Loaded>
  );
}

function Packages({ repo }: { repo: string }) {
  const { api } = useApp();
  const route = useRoute();
  const [filter, setFilter] = useState("");
  const [query, setQuery] = useState("");
  const [offset, setOffset] = useState(0);
  const [group, setGroup] = useState(route.query.get("group") ?? "");
  const [open, setOpen] = useState<string | null>(null);
  const groups = useAsync(() => api.groups(repo), [repo]);
  const page = useAsync(() => api.names(repo, query, offset, PAGE, group), [repo, query, offset, group]);
  const total = page.data?.total ?? 0;

  const apply = () => {
    const f = filter.trim();
    setOffset(0);
    setQuery(f && !/[*?[]/.test(f) ? `*${f}*` : f);
  };

  return (
    <>
      <form
        className="toolbar"
        onSubmit={(e) => {
          e.preventDefault();
          apply();
        }}
      >
        <input
          className="filter"
          placeholder="Имя или шаблон (nginx*, *-devel)…"
          value={filter}
          onChange={(e) => setFilter(e.target.value)}
          onBlur={apply}
        />
        {(groups.data ?? []).length > 0 && (
          <select
            value={group}
            onChange={(e) => {
              setOffset(0);
              setGroup(e.target.value);
            }}
          >
            <option value="">все группы</option>
            {(groups.data ?? []).map((g) => (
              <option key={g.id} value={g.id}>
                {g.name} ({g.type === "meta" ? "мета" : "смысл."})
              </option>
            ))}
          </select>
        )}
        <span className="muted">
          {total} пакетов
          {total > PAGE && ` · ${offset + 1}–${Math.min(offset + PAGE, total)}`}
        </span>
        {total > PAGE && (
          <span className="pager">
            <button type="button" className="btn btn-small" disabled={offset === 0} onClick={() => setOffset(Math.max(0, offset - PAGE))}>
              ←
            </button>
            <button type="button" className="btn btn-small" disabled={offset + PAGE >= total} onClick={() => setOffset(offset + PAGE)}>
              →
            </button>
          </span>
        )}
      </form>
      <Loaded {...page}>
        {({ rows }) =>
          rows.length === 0 ? (
            <Empty>{query ? "Ничего не найдено." : "Пакетов нет. Загрузите первый на вкладке «Загрузка»."}</Empty>
          ) : (
            <table className="grid">
              <thead>
                <tr>
                  <th>Пакет</th>
                  <th className="num">Версий</th>
                  <th>Последняя</th>
                  <th>Архитектура</th>
                  <th>Описание</th>
                  <th />
                </tr>
              </thead>
              <tbody>
                {rows.map((g) => [
                  <tr key={g.name} className="clickable" onClick={() => setOpen(open === g.name ? null : g.name)}>
                    <td>
                      <span className="caret">{open === g.name ? "▾" : "▸"}</span> <strong>{g.name}</strong>
                    </td>
                    <td className="num">
                      {g.versions}
                      {Number(g.disabled) > 0 && <span className="muted small"> ({g.disabled} откл.)</span>}
                    </td>
                    <td className="mono">{g.latest}</td>
                    <td>{g.arch}</td>
                    <td className="muted small">
                      {g.summary}
                      {g.groups &&
                        g.groups.split(" ").map((id) => (
                          <span key={id} className="chip" title="группа">
                            {id}
                          </span>
                        ))}
                    </td>
                    <td className="right">
                      {g.latest_dir && (
                        <a
                          className="btn btn-small"
                          href={href("repos", repo, "p", g.name, g.latest_dir)}
                          onClick={(e) => e.stopPropagation()}
                        >
                          Открыть
                        </a>
                      )}
                    </td>
                  </tr>,
                  open === g.name && (
                    <tr key={`${g.name}-detail`} className="detail">
                      <td colSpan={6}>
                        <Versions repo={repo} name={g.name} />
                      </td>
                    </tr>
                  ),
                ])}
              </tbody>
            </table>
          )
        }
      </Loaded>
    </>
  );
}

// ---------------------------------------------------------------- upload

interface UploadItem {
  file: File;
  progress: number;
  status: "queued" | "uploading" | "registering" | "done" | "error";
  message?: string;
  abort?: () => void;
}

function Upload({ repo, format }: { repo: string; format: string }) {
  const { api, notify, refresh, can } = useApp();
  const [items, setItems] = useState<UploadItem[]>([]);
  const [force, setForce] = useState(false);
  const [background, setBackground] = useState(false);
  const [drag, setDrag] = useState(false);
  const input = useRef<HTMLInputElement>(null);

  const patch = (file: File, p: Partial<UploadItem>) =>
    setItems((list) => list.map((x) => (x.file === file ? { ...x, ...p } : x)));

  const start = async (files: File[]) => {
    setItems((list) => [...list, ...files.map((file) => ({ file, progress: 0, status: "queued" as const }))]);
    // one stream at a time keeps the browser responsive; repoctld batches the
    // registrations of a repository into a single metadata render
    for (const file of files) {
      const up = api.upload(repo, file, force, (f) => patch(file, { progress: f }), background);
      patch(file, { status: "uploading", abort: up.abort });
      try {
        let r = await up.promise;
        if (background && one(r, "job")) {
          // bytes are stored; registration continues in a repoctld worker
          patch(file, { status: "registering", progress: 1, abort: undefined, message: `задача #${one(r, "job")}` });
          r = await api.job(one(r, "job"), true);
          if (one(r, "state") === "failed") throw new Error(one(r, "message") || one(r, "code"));
        }
        patch(file, { status: "done", progress: 1, message: `${one(r, "name")} ${one(r, "version")} → ${one(r, "path")}` });
      } catch (e) {
        patch(file, { status: "error", message: errorText(e) });
      }
    }
    notify("info", "Загрузка завершена");
    refresh();
  };

  const onDrop = (e: DragEvent) => {
    e.preventDefault();
    setDrag(false);
    if (e.dataTransfer.files.length) start([...e.dataTransfer.files]);
  };

  if (!can("maintainer")) return <Empty>Загрузка доступна ролям maintainer и admin.</Empty>;
  const accept =
    format === "rpm" ? ".rpm" : format === "deb" ? ".deb" : format === "pacman" ? ".zst,.xz,.gz,.tar" : format === "docker" ? ".tar" : undefined;
  return (
    <>
      <div
        className={`dropzone${drag ? " drag" : ""}`}
        onDragOver={(e) => {
          e.preventDefault();
          setDrag(true);
        }}
        onDragLeave={() => setDrag(false)}
        onDrop={onDrop}
        onClick={() => input.current?.click()}
      >
        <strong>Перетащите пакеты сюда</strong> или нажмите для выбора
        <div className="muted small">
          {format === "docker" ? "архив образа: docker save -o image.tar name:tag" : `файлы формата ${format}`}
        </div>
        <input
          ref={input}
          type="file"
          multiple
          hidden
          accept={accept}
          onChange={(e) => e.target.files && start([...e.target.files])}
        />
      </div>
      <label className="check">
        <input type="checkbox" checked={force} onChange={(e) => setForce(e.target.checked)} /> Заменять существующий
        файл той же версии (force)
      </label>
      <label className="check">
        <input type="checkbox" checked={background} onChange={(e) => setBackground(e.target.checked)} /> Регистрировать
        в фоне (ответ сразу после приёма файла, регистрация — задачей repoctld)
      </label>
      {items.length > 0 && (
        <table className="grid">
          <tbody>
            {items.map((it, i) => (
              <tr key={i}>
                <td className="mono">{it.file.name}</td>
                <td className="nowrap">{humanSize(it.file.size)}</td>
                <td style={{ width: "30%" }}>
                  <div className="progress">
                    <div className={`bar bar-${it.status}`} style={{ width: `${Math.round(it.progress * 100)}%` }} />
                  </div>
                </td>
                <td className={it.status === "error" ? "error-text" : "muted small"}>
                  {it.status === "uploading" ? `${Math.round(it.progress * 100)}%` : (it.message ?? it.status)}
                </td>
                <td>
                  {it.status === "uploading" && (
                    <button className="btn btn-small" onClick={() => it.abort?.()}>Отменить</button>
                  )}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </>
  );
}

// ---------------------------------------------------------------- connect

export function attrsOf(info: KV): Record<string, string> {
  const out: Record<string, string> = {};
  for (const [k, v] of Object.entries(info)) {
    if (k.startsWith("attr.")) out[k.slice(5)] = Array.isArray(v) ? v.join(" ") : v;
  }
  return out;
}

function Connect({ repo, info }: { repo: string; info: KV }) {
  const { urlFor } = useApp();
  const format = one(info, "format");
  const [url, setUrl] = useState(urlFor(repo));
  const [opts, setOpts] = useState<ConnectOptions>(() => {
    try {
      return JSON.parse(localStorage.getItem("repoctl.connect") ?? "{}") as ConnectOptions;
    } catch {
      return {};
    }
  });
  const update = (o: ConnectOptions) => {
    setOpts(o);
    localStorage.setItem("repoctl.connect", JSON.stringify({ caUrl: o.caUrl, caSha256: o.caSha256, debStyle: o.debStyle }));
  };
  const snippets = connectSnippets({ name: repo, format, url, attrs: attrsOf(info) }, opts);

  return (
    <div className="connect">
      <p>
        Команда подключает репозиторий <strong>{repo}</strong> к системе клиента. Скопируйте её и выполните на
        целевом хосте.
      </p>
      <div className="form inline-form">
        <label>
          Адрес репозитория
          <input value={url} onChange={(e) => setUrl(e.target.value)} />
        </label>
        {format === "deb" && (
          <label>
            Формат источника
            <select
              value={opts.debStyle ?? "deb822"}
              onChange={(e) => update({ ...opts, debStyle: e.target.value as "deb822" | "list" })}
            >
              <option value="deb822">deb822 (.sources, Debian 12+ / Ubuntu 24.04+)</option>
              <option value="list">одна строка (.list)</option>
            </select>
          </label>
        )}
        <label>
          CA-сертификат (если сертификат выпущен внутренним УЦ)
          <input
            placeholder="https://repo.srv.int/ca.crt"
            value={opts.caUrl ?? ""}
            onChange={(e) => update({ ...opts, caUrl: e.target.value || undefined })}
          />
        </label>
        {opts.caUrl && (
          <label>
            SHA-256 CA-файла (проверка перед установкой)
            <input
              placeholder="sha256sum ca.crt"
              value={opts.caSha256 ?? ""}
              onChange={(e) => update({ ...opts, caSha256: e.target.value.trim() || undefined })}
            />
          </label>
        )}
      </div>
      {snippets.map((s) => (
        <div key={s.title}>
          <h4>{s.title}</h4>
          {s.note && <p className="hint">{s.note}</p>}
          <CopyBlock text={s.script} label={`подключение ${repo}`} />
        </div>
      ))}
    </div>
  );
}

// ---------------------------------------------------------------- settings

function Settings({ repo, info }: { repo: string; info: KV }) {
  const { api, can, urlFor } = useApp();
  const [purge, setPurge] = useState(false);
  const attrs = attrsOf(info);
  return (
    <>
      <KeyValue
        rows={[
          ["Имя", repo],
          ["Формат", formatBadge(one(info, "format"))],
          ["Каталог", <code>{one(info, "path")}</code>],
          ["Публичный адрес", <a href={urlFor(repo)} target="_blank" rel="noreferrer">{urlFor(repo)}</a>],
          ["Конфигурация", <code>{one(info, "config")}</code>],
          ["Активных версий", one(info, "enabled")],
          ["Отключённых", one(info, "disabled")],
          ["Нераспознанных файлов", one(info, "invalid")],
          ["Алиасов", one(info, "aliases")],
          ["Групп", `${one(info, "groups")} (мета: ${one(info, "groups.meta")})`],
          [
            "Загрузка при старте",
            <>
              <code>start_from {one(info, "start_from")}</code>{" "}
              <span className="muted">
                · последняя: {one(info, "loaded_mode")}, {one(info, "load_ms")} мс, из метаданных{" "}
                {one(info, "loaded_from_metadata")}, разобрано {one(info, "loaded_parsed")}
              </span>
            </>,
          ],
          [
            "Не разобрано",
            Number(one(info, "unparsed") || 0) > 0 ? (
              <span title="файлы, не описанные метаданными: разбираются при следующей генерации метаданных (отключённые версии — только по запросу)">
                {one(info, "unparsed")}
              </span>
            ) : (
              "0"
            ),
          ],
          ...Object.entries(attrs).map(([k, v]) => [k, <code>{v}</code>] as [string, ReactNode]),
        ]}
      />
      <div className="actions spaced">
        {can("maintainer") && <ActionButton label="Перегенерировать метаданные" run={() => api.render(repo)} />}
        {can("maintainer") && (
          <ActionButton
            label="Полная проверка pool"
            confirm={`Разобрать заново все файлы пакетов ${repo}? Для больших репозиториев это долго; метаданные перезапишутся только при расхождениях.`}
            run={() => api.load(repo, "pool")}
          />
        )}
      </div>
      {can("admin") && (
        <div className="danger-zone">
          <h4>Удаление репозитория</h4>
          <p className="hint">
            Удаляется только конфигурация, созданная через UI/REST (repos.d). Репозитории из основного конфига
            редактируются вручную.
          </p>
          <label className="check">
            <input type="checkbox" checked={purge} onChange={(e) => setPurge(e.target.checked)} /> Удалить также все
            файлы ({one(info, "path")})
          </label>
          <ActionButton
            danger
            label="Удалить репозиторий"
            confirm={`Удалить репозиторий ${repo}${purge ? " вместе со всеми пакетами" : ""}?`}
            run={async () => {
              const r = await api.deleteRepo(repo, purge);
              navigate("#/repos");
              return r;
            }}
          />
        </div>
      )}
    </>
  );
}

// ---------------------------------------------------------------- page

export default function RepoPage({ repo, tab }: { repo: string; tab: string }) {
  const { api, urlFor } = useApp();
  const info = useAsync(() => api.repo(repo), [repo]);
  const summary = useAsync(() => (tab === "summary" ? api.summary(repo) : Promise.resolve("")), [repo, tab]);
  const tabs: [string, string][] = [
    ["packages", "Пакеты"],
    ["groups", "Группы"],
    ["upload", "Загрузка"],
    ["publish", "Как загрузить"],
    ["connect", "Подключение"],
    ["graph", "Граф зависимостей"],
    ["summary", "Сводка"],
    ["settings", "Настройки"],
  ];
  return (
    <div className="page">
      <Loaded {...info}>
        {(i) => (
          <>
            <div className="page-head">
              <h2>
                {repo} {formatBadge(one(i, "format"))}
              </h2>
              <a className="muted" href={urlFor(repo)} target="_blank" rel="noreferrer">
                {urlFor(repo)}
              </a>
            </div>
            <Tabs tabs={tabs} active={tab} hrefFor={(t) => href("repos", repo, t)} />
            {tab === "packages" && <Packages repo={repo} />}
            {tab === "upload" && <Upload repo={repo} format={one(i, "format")} />}
            {tab === "groups" && <Groups repo={repo} format={one(i, "format")} />}
            {tab === "publish" && <RepoPublish repo={repo} format={one(i, "format")} />}
            {tab === "connect" && <Connect repo={repo} info={i} />}
            {tab === "graph" && <Graph repo={repo} />}
            {tab === "summary" && <Loaded {...summary}>{(t) => <pre className="text-block">{t}</pre>}</Loaded>}
            {tab === "settings" && <Settings repo={repo} info={i} />}
          </>
        )}
      </Loaded>
    </div>
  );
}
