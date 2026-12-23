import { useEffect, useState } from "react";
import type { FormEvent } from "react";
import type { SearchRow } from "../api";
import { href, useApp } from "../app";
import { Empty, Spinner } from "../components";

export default function Search({ initial }: { initial: string }) {
  const { api, fail } = useApp();
  const [q, setQ] = useState(initial);
  const [rows, setRows] = useState<SearchRow[] | null>(null);
  const [busy, setBusy] = useState(false);

  const run = async (e?: FormEvent) => {
    e?.preventDefault();
    if (!q.trim()) return;
    setBusy(true);
    try {
      setRows(await api.search(q.trim()));
      window.history.replaceState(null, "", `#/search?q=${encodeURIComponent(q.trim())}`);
    } catch (err) {
      fail(err);
    } finally {
      setBusy(false);
    }
  };

  useEffect(() => {
    if (initial) void run();
    // run once for a deep link (#/search?q=...)
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  return (
    <div className="page">
      <div className="page-head">
        <h2>Поиск по всем репозиториям</h2>
      </div>
      <form className="row" onSubmit={run}>
        <input
          className="grow"
          autoFocus
          placeholder="имя или часть описания; маски: lib*, *-devel"
          value={q}
          onChange={(e) => setQ(e.target.value)}
        />
        <button className="btn btn-primary" disabled={busy}>{busy ? <Spinner /> : "Найти"}</button>
      </form>
      {rows !== null &&
        (rows.length === 0 ? (
          <Empty>Ничего не найдено.</Empty>
        ) : (
          <table className="grid">
            <thead>
              <tr>
                <th>Репозиторий</th>
                <th>Пакет</th>
                <th>Версия</th>
                <th>Arch</th>
                <th>Описание</th>
              </tr>
            </thead>
            <tbody>
              {rows.map((r, i) => (
                <tr key={i}>
                  <td><a href={href("repos", r.repository)}>{r.repository}</a></td>
                  <td><a href={href("repos", r.repository, "p", r.name, r.version)}>{r.name}</a></td>
                  <td className="mono">{r.version}</td>
                  <td>{r.arch}</td>
                  <td className="muted">{r.summary}</td>
                </tr>
              ))}
            </tbody>
          </table>
        ))}
    </div>
  );
}
