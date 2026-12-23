import { href, useApp, useAsync, useRoute } from "./app";
import Daemon from "./pages/Daemon";
import Dashboard from "./pages/Dashboard";
import PublishPage from "./pages/Publish";
import PackagePage from "./pages/Package";
import RepoPage from "./pages/Repo";
import Repos from "./pages/Repos";
import Search from "./pages/Search";

function Health() {
  const { api } = useApp();
  const ping = useAsync(async () => {
    const t = performance.now();
    await api.ping();
    return Math.round(performance.now() - t);
  }, [], 15000);
  if (ping.error) return <span className="health health-down" title="repoctld недоступен">● repoctld недоступен</span>;
  if (ping.data === undefined) return <span className="health">● …</span>;
  return <span className="health health-up" title="ответ repoctld">● repoctld {ping.data} мс</span>;
}

/** UI, repoctlws and repoctld versions (1.6.1). */
function Versions() {
  const { api } = useApp();
  const info = useAsync(() => api.info(), [], 300000);
  const cfg = useAsync(() => api.config(), [], 300000);
  const d = info.data ? String(info.data.version ?? "") : "";
  const ws = cfg.data?.version ?? "";
  const all = [__UI_VERSION__, ws, d].filter(Boolean);
  const same = all.every((v) => v === __UI_VERSION__);
  return (
    <div className="versions-line" title={`UI ${__UI_VERSION__} · repoctlws ${ws || "?"} · repoctld ${d || "?"}`}>
      repoctl {__UI_VERSION__}
      {!same && (
        <div className="error-text">
          repoctlws {ws || "?"} · repoctld {d || "?"}
        </div>
      )}
    </div>
  );
}

export default function Layout() {
  const { who, logout } = useApp();
  const route = useRoute();
  const [section, ...rest] = route.path;
  let page;
  if (!section) page = <Dashboard />;
  else if (section === "repos" && rest.length === 0) page = <Repos />;
  else if (section === "repos" && rest[1] === "p" && rest[2] && rest[3])
    page = <PackagePage repo={rest[0]!} name={rest[2]} version={rest[3]} tab={rest[4] ?? "overview"} />;
  else if (section === "repos" && rest[0]) page = <RepoPage repo={rest[0]} tab={rest[1] ?? "packages"} />;
  else if (section === "search") page = <Search initial={route.query.get("q") ?? ""} />;
  else if (section === "daemon") page = <Daemon />;
  else if (section === "publish") page = <PublishPage />;
  else page = <div className="pad">Страница не найдена. <a href="#/">На главную</a></div>;

  const nav: [string, string, boolean][] = [
    ["#/", "Обзор", !section],
    ["#/repos", "Репозитории", section === "repos"],
    ["#/publish", "Публикация", section === "publish"],
    ["#/search", "Поиск", section === "search"],
    ["#/daemon", "Демон", section === "daemon"],
  ];
  return (
    <div className="shell">
      <aside className="sidebar">
        <a className="brand" href="#/">
          <img src="/favicon.svg" alt="" width={22} height={22} /> repoctl
        </a>
        <nav>
          {nav.map(([to, label, active]) => (
            <a key={to} href={to} className={active ? "nav active" : "nav"}>
              {label}
            </a>
          ))}
        </nav>
        <div className="sidebar-foot">
          <Health />
          <Versions />
        </div>
      </aside>
      <div className="main">
        <header className="topbar">
          <div className="crumbs">
            {section === "repos" && rest[0] && (
              <>
                <a href="#/repos">Репозитории</a> / <a href={href("repos", rest[0])}>{rest[0]}</a>
                {rest[2] && (
                  <>
                    {" "}/ {rest[2]} {rest[3]}
                  </>
                )}
              </>
            )}
          </div>
          <div className="user">
            <span title={`группы: ${who.groups.join(", ") || "—"}`}>
              {who.user} <span className="muted">({who.roles.join(", ") || "без роли"}, {who.method})</span>
            </span>
            <button className="btn btn-small" onClick={logout}>Выйти</button>
          </div>
        </header>
        <main className="content">{page}</main>
      </div>
    </div>
  );
}
