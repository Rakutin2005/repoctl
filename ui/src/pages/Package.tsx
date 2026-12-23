import { useMemo, useState } from "react";
import type { ReactNode } from "react";
import { many, one } from "../api";
import type { KV, MigrateRow } from "../api";
import { href, navigate, useApp, useAsync } from "../app";
import { installCommand } from "../connect";
import { ActionButton, Badge, CopyBlock, Empty, KeyValue, Loaded, Tabs, humanSize, stateBadge } from "../components";

const RELATIONS = [
  "requires", "provides", "conflicts", "obsoletes", "recommends", "suggests",
  "supplements", "enhances", "replaces", "breaks", "optional", "build-requires",
];

function Files({ repo, name, version }: { repo: string; name: string; version: string }) {
  const { api } = useApp();
  const files = useAsync(() => api.files(repo, name, version), [repo, name, version]);
  const [filter, setFilter] = useState("");
  return (
    <Loaded {...files}>
      {(list) => (
        <>
          <div className="toolbar">
            <input className="filter" placeholder="Фильтр путей…" value={filter} onChange={(e) => setFilter(e.target.value)} />
            <span className="muted">{list.length} записей</span>
          </div>
          <table className="grid mono small">
            <tbody>
              {list
                .filter((f) => !filter || f.path.includes(filter))
                .slice(0, 2000)
                .map((f) => (
                  <tr key={f.path}>
                    <td className="nowrap">{f.type}</td>
                    <td className="nowrap">{f.mode}</td>
                    <td>
                      {f.path}
                      {f.target && <span className="muted"> → {f.target}</span>}
                    </td>
                  </tr>
                ))}
            </tbody>
          </table>
        </>
      )}
    </Loaded>
  );
}

function Deps({ repo, name, version }: { repo: string; name: string; version: string }) {
  const { api } = useApp();
  const deps = useAsync(() => api.deps(repo, name, version), [repo, name, version]);
  const rdeps = useAsync(() => api.rdeps(repo, name), [repo, name]);
  return (
    <div className="two-col">
      <div>
        <h4>Зависимости и их поставщики в репозитории</h4>
        <Loaded {...deps}>
          {(list) => {
            const resolvable = list.filter((d) => d.provider !== "-");
            return resolvable.length === 0 ? (
              <Empty>Нет зависимостей.</Empty>
            ) : (
              <table className="grid small">
                <tbody>
                  {resolvable.map((d, i) => (
                    <tr key={i}>
                      <td><Badge>{d.kind}</Badge></td>
                      <td className="mono">{d.dependency}</td>
                      <td>
                        {d.provider === "MISSING" ? (
                          <span className="muted" title="Не найдено в этом репозитории (может прийти из базовой системы)">
                            вне репозитория
                          </span>
                        ) : (
                          <a href={href("repos", repo, "p", d.provider.split(" ")[0] ?? "", d.provider.split(" ")[1] ?? "")}>
                            {d.provider}
                          </a>
                        )}
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            );
          }}
        </Loaded>
      </div>
      <div>
        <h4>От пакета зависят</h4>
        <Loaded {...rdeps}>
          {(list) =>
            list.length === 0 ? (
              <Empty>Никто.</Empty>
            ) : (
              <ul className="plain">
                {list.map((r) => (
                  <li key={r.dependent}>
                    <a href={href("repos", repo)} onClick={(e) => {
                      e.preventDefault();
                      navigate(`#/search?q=${encodeURIComponent(r.dependent)}`);
                    }}>{r.dependent}</a>
                  </li>
                ))}
              </ul>
            )
          }
        </Loaded>
      </div>
    </div>
  );
}

function Versioning({ repo, name, version, aliases }: { repo: string; name: string; version: string; aliases: string[] }) {
  const { api, can, fail } = useApp();
  const [alias, setAlias] = useState("");
  const [part, setPart] = useState("auto");
  const [next, setNext] = useState<string>();
  return (
    <div className="two-col">
      <div>
        <h4>Алиасы</h4>
        <p className="hint">
          Алиас — символьная ссылка <code>pool/{name}/&lt;алиас&gt; → {version}</code>. Для docker алиас становится
          дополнительным тегом.
        </p>
        <div className="chips">
          {aliases.length === 0 && <span className="muted">нет</span>}
          {aliases.map((a) => (
            <span className="chip" key={a}>
              {a}
              {can("maintainer") && (
                <ActionButton small label="✕" title="удалить алиас" run={() => api.unalias(repo, name, a)} />
              )}
            </span>
          ))}
        </div>
        {can("maintainer") && (
          <div className="row">
            <input placeholder="stable, latest, prod…" value={alias} onChange={(e) => setAlias(e.target.value)} />
            <ActionButton
              label="Назначить на эту версию"
              disabled={!alias}
              run={async () => {
                const r = await api.alias(repo, name, alias, version);
                setAlias("");
                return r;
              }}
            />
          </div>
        )}
      </div>
      <div>
        <h4>Следующая версия (для CI)</h4>
        <div className="row">
          <select value={part} onChange={(e) => setPart(e.target.value)}>
            <option value="auto">auto</option>
            <option value="release">release</option>
            <option value="patch">patch</option>
            <option value="minor">minor</option>
            <option value="major">major</option>
          </select>
          <button
            className="btn"
            disabled={!can("maintainer")}
            onClick={() => api.nextVersion(repo, name, part).then(setNext).catch(fail)}
          >
            Вычислить
          </button>
          {next && <code className="big">{next}</code>}
        </div>
        <p className="hint">
          REST: <code>GET /api/v1/repos/{repo}/packages/{name}/next-version?part={part}</code>
        </p>
      </div>
    </div>
  );
}

/** SHOW lists alternatives as separate "x (alternative)" lines; the editor uses "a | b". */
export function relationLines(values: string[]): string[] {
  const out: string[] = [];
  for (const v of values) {
    const alt = v.endsWith(" (alternative)");
    const text = alt ? v.slice(0, -" (alternative)".length) : v;
    if (alt && out.length) out[out.length - 1] += ` | ${text}`;
    else out.push(text);
  }
  return out;
}

const EDIT_RELATIONS = RELATIONS.filter((r) => r !== "build-requires");

function Editor({ repo, name, version, format, p }: { repo: string; name: string; version: string; format: string; p: KV }) {
  const { api, can } = useApp();
  const packagerKey = format === "deb" ? "maintainer" : "packager";
  const groupKey = format === "deb" ? "section" : "group";
  const initial = useMemo(() => {
    const f: Record<string, string> = {
      version: one(p, "version"),
      summary: one(p, "summary"),
      description: one(p, "attr.description"),
      license: one(p, "license"),
      vendor: one(p, "vendor"),
      url: one(p, "attr.url"),
      [packagerKey]: one(p, `attr.${packagerKey}`) || one(p, "attr.packager"),
      [groupKey]: one(p, `attr.${groupKey}`),
    };
    for (const r of EDIT_RELATIONS) f[r] = relationLines(many(p, r)).join("\n");
    return f;
  }, [p, packagerKey, groupKey]);
  const [form, setForm] = useState(initial);
  const [extra, setExtra] = useState<string[]>([]);
  const changed = Object.keys(form).filter((k) => form[k] !== initial[k]);
  const set = (k: string) => (e: { target: { value: string } }) => setForm({ ...form, [k]: e.target.value });

  if (format === "docker") {
    return <Empty>Метаданные docker-образа входят в его digest; меняйте образ и загружайте новый тег.</Empty>;
  }
  if (!can("maintainer")) return <Empty>Редактирование доступно ролям maintainer и admin.</Empty>;
  const shownRelations = EDIT_RELATIONS.filter((r) => initial[r] || extra.includes(r));
  const text = (k: string, label: string, hint?: string) => (
    <label key={k}>
      {label}
      <input value={form[k] ?? ""} onChange={set(k)} className={form[k] !== initial[k] ? "changed" : ""} />
      {hint && <span className="hint">{hint}</span>}
    </label>
  );
  return (
    <div className="editor">
      <p className="hint">
        repoctld перезаписывает метаданные внутри файла пакета ({format}); содержимое (payload, файлы, скрипты)
        сохраняется байт в байт. Подпись пакета при этом снимается. Если изменить версию, пакет сохранится как новая
        версия рядом с текущей. Метаданные репозитория обновляются сразу после сохранения.
      </p>
      <div className="form two-col">
        <div>
          {text("version", "Версия", "[epoch:]версия[-релиз]")}
          {text("summary", "Краткое описание")}
          <label>
            Описание
            <textarea
              rows={6}
              value={form.description}
              onChange={set("description")}
              className={form.description !== initial.description ? "changed" : ""}
            />
          </label>
          {text("license", "Лицензия")}
          {text("vendor", "Поставщик (vendor)")}
          {text("url", "URL проекта")}
          {text(packagerKey, format === "deb" ? "Maintainer" : "Packager")}
          {text(groupKey, format === "deb" ? "Section" : "Группа (group)")}
        </div>
        <div>
          {shownRelations.map((r) => (
            <label key={r}>
              {r}
              <textarea
                rows={Math.min(10, Math.max(2, (form[r] ?? "").split("\n").length + 1))}
                className={`mono small${form[r] !== initial[r] ? " changed" : ""}`}
                value={form[r] ?? ""}
                onChange={set(r)}
                placeholder="имя [оператор версия], по одной на строку; альтернативы: a | b"
              />
            </label>
          ))}
          <label>
            Добавить отношение
            <select value="" onChange={(e) => e.target.value && setExtra([...extra, e.target.value])}>
              <option value="">—</option>
              {EDIT_RELATIONS.filter((r) => !shownRelations.includes(r)).map((r) => (
                <option key={r} value={r}>
                  {r}
                </option>
              ))}
            </select>
          </label>
        </div>
      </div>
      <div className="actions spaced">
        <ActionButton
          label={changed.length ? `Сохранить изменения (${changed.length})` : "Нет изменений"}
          disabled={!changed.length || !(form.version ?? "").trim()}
          confirm={
            form.version !== initial.version
              ? `Сохранить как новую версию ${form.version}? Версия ${initial.version} останется.`
              : undefined
          }
          run={async () => {
            const body: Record<string, string | string[]> = {};
            for (const k of changed) {
              const v = form[k] ?? "";
              body[k] = EDIT_RELATIONS.includes(k)
                ? v.split("\n").map((l) => l.trim()).filter(Boolean)
                : v;
            }
            const r = await api.edit(repo, name, version, body);
            const nv = one(r, "version");
            if (nv && nv !== version) navigate(href("repos", repo, "p", name, nv, "edit"));
            return `${name} ${nv || version}: сохранено`;
          }}
        />
        {changed.length > 0 && (
          <button className="btn" onClick={() => setForm(initial)}>
            Сбросить
          </button>
        )}
        {changed.length > 0 && <span className="muted small">изменено: {changed.join(", ")}</span>}
      </div>
    </div>
  );
}

function Migrate({ repo, name, version, format }: { repo: string; name: string; version: string; format: string }) {
  const { api, can } = useApp();
  const repos = useAsync(() => api.repos(), []);
  const [to, setTo] = useState("");
  const [scope, setScope] = useState<"this" | "all">("this");
  const [move, setMove] = useState(false);
  const [force, setForce] = useState(false);
  const [rows, setRows] = useState<MigrateRow[]>([]);
  const targets = (repos.data ?? []).filter((r) => r.format === format && r.name !== repo);

  if (!can("maintainer")) return <Empty>Перенос доступен ролям maintainer и admin.</Empty>;
  return (
    <>
      <p className="hint">
        Копирует пакет в другой репозиторий того же формата ({format}) — например, из <code>testing</code> в{" "}
        <code>stable</code>. Целевой репозиторий регистрирует файл как обычную загрузку и перегенерирует метаданные. При
        переносе версия удаляется из исходного репозитория только после успешной регистрации (нужно право удаления).
      </p>
      <Loaded {...repos}>
        {() =>
          targets.length === 0 ? (
            <Empty>Нет других репозиториев формата {format}.</Empty>
          ) : (
            <div className="form inline-form">
              <label>
                Куда
                <select value={to} onChange={(e) => setTo(e.target.value)}>
                  <option value="">— выберите репозиторий —</option>
                  {targets.map((r) => (
                    <option key={r.name} value={r.name}>
                      {r.name}
                    </option>
                  ))}
                </select>
              </label>
              <label>
                Что
                <select value={scope} onChange={(e) => setScope(e.target.value as "this" | "all")}>
                  <option value="this">версию {version}</option>
                  <option value="all">все активные версии {name}</option>
                </select>
              </label>
              <label className="check">
                <input type="checkbox" checked={move} onChange={(e) => setMove(e.target.checked)} /> Перенести (удалить из{" "}
                {repo})
              </label>
              <label className="check">
                <input type="checkbox" checked={force} onChange={(e) => setForce(e.target.checked)} /> Заменить, если версия
                уже есть в целевом
              </label>
              <ActionButton
                label={move ? "Перенести" : "Скопировать"}
                disabled={!to}
                confirm={move ? `Перенести ${name} ${scope === "this" ? version : "(все версии)"} из ${repo} в ${to}?` : undefined}
                run={async () => {
                  const r = await api.migrate(repo, name, to, { version: scope === "this" ? version : undefined, move, force });
                  setRows(r);
                  if (move) navigate(href("repos", repo)); // this version left the repository
                  return `${move ? "Перенесено" : "Скопировано"} версий: ${r.length}`;
                }}
              />
            </div>
          )
        }
      </Loaded>
      {rows.length > 0 && (
        <table className="grid">
          <tbody>
            {rows.map((r) => (
              <tr key={`${r.version}-${r.file}`}>
                <td className="mono">{r.version}</td>
                <td className="mono small muted">{r.file}</td>
                <td>
                  {r.from} → <a href={href("repos", r.to, "p", r.name, r.version)}>{r.to}</a>
                </td>
                <td>{r.message}</td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
    </>
  );
}

export default function PackagePage(props: { repo: string; name: string; version: string; tab: string }) {
  const { repo, name, version, tab } = props;
  const { api, can, urlFor } = useApp();
  const info = useAsync(() => api.repo(repo), [repo]);
  const pkg = useAsync(() => api.show(repo, name, version), [repo, name, version]);
  const tabs: [string, string][] = [
    ["overview", "Обзор"],
    ["relations", "Отношения"],
    ["deps", "Зависимости"],
    ["files", "Файлы"],
    ["versions", "Алиасы и версии"],
    ["edit", "Редактор"],
    ["migrate", "Перенос"],
  ];
  return (
    <div className="page">
      <Loaded {...pkg}>
        {(p) => {
          const state = one(p, "state");
          const attrs = Object.entries(p).filter(([k]) => k.startsWith("attr."));
          const format = info.data ? one(info.data, "format") : "";
          const realVersion = one(p, "version");
          return (
            <>
              <div className="page-head">
                <h2>
                  {one(p, "name")} <span className="mono muted">{realVersion}</span> {stateBadge(state)}
                </h2>
                <div className="actions">
                  {can("maintainer") && (
                    <ActionButton
                      label={state === "disabled" ? "Включить" : "Отключить"}
                      run={() => api.setEnabled(repo, name, realVersion, state === "disabled")}
                    />
                  )}
                  {can("admin") && (
                    <ActionButton
                      danger
                      label="Удалить версию"
                      confirm={`Удалить ${name} ${realVersion}?`}
                      run={async () => {
                        const r = await api.deleteVersion(repo, name, realVersion);
                        navigate(href("repos", repo));
                        return r;
                      }}
                    />
                  )}
                </div>
              </div>
              <p>{one(p, "summary")}</p>
              <Tabs tabs={tabs} active={tab} hrefFor={(t) => href("repos", repo, "p", name, version, t)} />
              {tab === "overview" && (
                <>
                  {format && (
                    <CopyBlock label="установка" text={installCommand(format, urlFor(repo), name, realVersion) + "\n"} />
                  )}
                  <KeyValue
                    rows={[
                      ["Архитектура", one(p, "arch")],
                      ["Epoch / версия / релиз", `${one(p, "epoch")} / ${one(p, "upstream")} / ${one(p, "release")}`],
                      ["Лицензия", one(p, "license")],
                      ["Поставщик", one(p, "vendor")],
                      ["Файл", <a href={urlFor(repo) + one(p, "path")}>{one(p, "path")}</a>],
                      ["Размер", humanSize(Number(one(p, "attr.file.size")))],
                      ["SHA-256", <code className="small">{one(p, "attr.file.sha256")}</code>],
                      ["Файлов в пакете", one(p, "files")],
                    ]}
                  />
                  {one(p, "attr.description") && <pre className="text-block">{one(p, "attr.description")}</pre>}
                  <details>
                    <summary>Все атрибуты ({attrs.length})</summary>
                    <KeyValue
                      rows={attrs
                        .filter(([k]) => k !== "attr.description")
                        .map(([k, v]) => [k.slice(5), <span className="pre-wrap small">{Array.isArray(v) ? v.join("\n") : v}</span>] as [string, ReactNode])}
                    />
                  </details>
                </>
              )}
              {tab === "relations" && (
                <KeyValue
                  rows={RELATIONS.filter((r) => many(p, r).length).map(
                    (r) => [r, <ul className="plain mono small">{many(p, r).map((d) => <li key={d}>{d}</li>)}</ul>] as [string, ReactNode],
                  )}
                />
              )}
              {tab === "deps" && <Deps repo={repo} name={name} version={realVersion} />}
              {tab === "files" && <Files repo={repo} name={name} version={realVersion} />}
              {tab === "edit" && format && (
                <Editor key={realVersion} repo={repo} name={name} version={realVersion} format={format} p={p} />
              )}
              {tab === "migrate" && <Migrate repo={repo} name={name} version={realVersion} format={format} />}
              {tab === "versions" && (
                <Versioning repo={repo} name={name} version={realVersion} aliases={many(p, "attr.alias")} />
              )}
            </>
          );
        }}
      </Loaded>
    </div>
  );
}
