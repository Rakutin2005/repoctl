import { many, one } from "../api";
import { href, useApp, useAsync } from "../app";
import { ActionButton, Loaded, formatBadge, humanSize, workBadge } from "../components";

export default function Dashboard() {
  const { api, can, urlFor } = useApp();
  const info = useAsync(() => api.info(), [], 30000);
  // STATUS is answered by repoctld's main thread, so it is cheap to poll
  const status = useAsync(() => api.status(), [], 5000);
  const repos = useAsync(() => api.repos(), [], 30000);
  // walks the repositories in a repoctld client thread: refresh rarely
  const usage = useAsync(() => api.usage(), [], 120000);
  const names = (repos.data ?? []).reduce((n, r) => n + Number(r.packages || 0), 0);
  const groups = (repos.data ?? []).reduce((n, r) => n + Number(r.groups || 0), 0);
  const st = status.data ?? {};
  const u = usage.data;
  const fill = u && u.size ? 1 - u.avail / u.size : 0;
  const bytesOf = (repo: string) => u?.repos.find((x) => x.repository === repo)?.bytes;

  return (
    <div className="page">
      <div className="page-head">
        <h2>Обзор</h2>
        <div className="actions">
          {can("maintainer") && (
            <ActionButton label="Перегенерировать всё" run={() => api.renderAll()} done="Рендер поставлен в очередь" />
          )}
        </div>
      </div>
      <Loaded {...info}>
        {(i) => (
          <div className="stats">
            <div className="stat">
              <span className="stat-value">{one(i, "repositories")}</span>
              <span className="stat-label">репозиториев</span>
            </div>
            <div className="stat">
              <span className="stat-value">{repos.data ? names : "…"}</span>
              <span className="stat-label">пакетов</span>
            </div>
            <div className="stat">
              <span className="stat-value">{repos.data ? groups : "…"}</span>
              <span className="stat-label">групп пакетов</span>
            </div>
            <div className="stat">
              <span className="stat-value">{u ? humanSize(u.used) : "…"}</span>
              <span className="stat-label">занято репозиториями</span>
            </div>
            <div className="stat">
              <span className="stat-value">{u ? humanSize(u.avail) : "…"}</span>
              <span className="stat-label">свободно{u && u.size ? ` из ${humanSize(u.size)}` : ""}</span>
              {u && u.size > 0 && (
                <div className={`meter${fill > 0.95 ? " full" : fill > 0.85 ? " warn" : ""}`} title={`${Math.round(fill * 100)}% занято`}>
                  <div style={{ width: `${Math.round(fill * 100)}%` }} />
                </div>
              )}
            </div>
            <div className="stat">
              <span className="stat-value">
                {status.data ? Number(one(st, "jobs.queued")) + Number(one(st, "jobs.running")) : "…"}
              </span>
              <span className="stat-label">
                задач · {status.data ? workBadge(one(st, "state")) : "…"}
                {Number(one(st, "jobs.failed")) > 0 && ` · ошибок: ${one(st, "jobs.failed")}`}
              </span>
            </div>
            <div className="stat">
              <span className="stat-value">{many(i, "module").length}</span>
              <span className="stat-label">модулей: {many(i, "module").join(", ")}</span>
            </div>
            <div className="stat">
              <span className="stat-value">{one(i, "version")}</span>
              <span className="stat-label">repoctld · лимит загрузки {humanSize(Number(one(i, "max_upload")))}</span>
            </div>
          </div>
        )}
      </Loaded>
      <h3>Репозитории</h3>
      <Loaded {...repos}>
        {(list) => (
          <table className="grid">
            <thead>
              <tr>
                <th>Имя</th>
                <th>Формат</th>
                <th className="num">Пакетов</th>
                <th className="num">Групп</th>
                <th className="num">Занято</th>
                <th>Состояние</th>
                <th>Адрес</th>
              </tr>
            </thead>
            <tbody>
              {list.map((r) => (
                <tr key={r.name}>
                  <td>
                    <a href={href("repos", r.name)}>{r.name}</a>
                  </td>
                  <td>{formatBadge(r.format)}</td>
                  <td className="num">{r.packages}</td>
                  <td className="num">{r.groups ?? 0}</td>
                  <td className="num">{bytesOf(r.name) !== undefined ? humanSize(Number(bytesOf(r.name))) : "…"}</td>
                  <td>{workBadge(r.state ?? "")}</td>
                  <td>
                    <a href={urlFor(r.name)} target="_blank" rel="noreferrer">
                      {urlFor(r.name)}
                    </a>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </Loaded>
    </div>
  );
}
