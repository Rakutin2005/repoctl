import { many, one } from "../api";
import { useApp, useAsync } from "../app";
import { ActionButton, Empty, KeyValue, Loaded, humanSize, workBadge } from "../components";

export default function Daemon() {
  const { api, who, can, repoUrlTemplate } = useApp();
  const info = useAsync(() => api.info(), [], 30000);
  const status = useAsync(() => api.status(), [], 3000);
  const jobs = useAsync(() => api.jobs(), [], 3000);
  const usage = useAsync(() => api.usage(), [], 120000);
  const cfg = useAsync(() => api.config(), []);
  return (
    <div className="page">
      <div className="page-head">
        <h2>Демон repoctld</h2>
        <div className="actions">
          {can("maintainer") && <ActionButton label="Перегенерировать всё" run={() => api.renderAll()} />}
          {can("admin") && (
            <ActionButton
              label="Перечитать конфигурацию"
              confirm="Перечитать repoctld.conf и repos.d/*.conf? При ошибке останется текущая конфигурация."
              run={() => api.reload()}
            />
          )}
        </div>
      </div>
      <Loaded {...info}>
        {(i) => (
          <KeyValue
            rows={[
              ["Версия repoctld", one(i, "version")],
              ["Версия repoctlws", cfg.data?.version ?? "…"],
              ["Версия интерфейса", __UI_VERSION__],
              ["Корень", <code>{one(i, "root")}</code>],
              ["Сокет", <code>{one(i, "socket")}</code>],
              ["Конфигурация", <code>{one(i, "config")}</code>],
              ["Лимит загрузки", humanSize(Number(one(i, "max_upload")))],
              ["Репозиториев", one(i, "repositories")],
              ["Модули", many(i, "module").join(", ")],
              ["Шаблон адреса репозитория", <code>{repoUrlTemplate ?? `https://{name}.${window.location.hostname}/`}</code>],
            ]}
          />
        )}
      </Loaded>
      <h3>Состояние</h3>
      <Loaded {...status}>
        {(s) => (
          <KeyValue
            rows={[
              ["Состояние", workBadge(one(s, "state"))],
              ["Работает", `${Math.round(Number(one(s, "uptime")) / 60)} мин`],
              ["Рабочих потоков", one(s, "workers")],
              ["Клиентов сейчас", one(s, "clients")],
              [
                "Задачи",
                `в очереди ${one(s, "jobs.queued")}, выполняется ${one(s, "jobs.running")}, ` +
                  `завершено ${one(s, "jobs.done")}, с ошибкой ${one(s, "jobs.failed")}`,
              ],
              [
                "Репозитории",
                `${one(s, "repositories")} (загружается ${one(s, "repositories.loading")}, ` +
                  `с ошибкой ${one(s, "repositories.error")})`,
              ],
            ]}
          />
        )}
      </Loaded>
      <h3>Дисковое пространство</h3>
      <Loaded {...usage}>
        {(u) => (
          <>
            <KeyValue
              rows={[
                ["Корень", <code>{one(info.data ?? {}, "root")}</code>],
                ["Файловая система", `${humanSize(u.size)}, свободно ${humanSize(u.avail)} (${u.size ? Math.round((u.avail / u.size) * 100) : 0}%)`],
                ["Занято репозиториями", humanSize(u.used)],
              ]}
            />
            <table className="grid">
              <thead>
                <tr>
                  <th>Репозиторий</th>
                  <th className="num">Всего</th>
                  <th className="num">Пакеты</th>
                  <th className="num">Метаданные</th>
                  <th className="num">Загрузки в процессе</th>
                  <th className="num">Файлов</th>
                </tr>
              </thead>
              <tbody>
                {u.repos.map((r) => (
                  <tr key={r.repository}>
                    <td>{r.repository}</td>
                    <td className="num">{humanSize(Number(r.bytes))}</td>
                    <td className="num">{humanSize(Number(r.packages))}</td>
                    <td className="num">{humanSize(Number(r.metadata))}</td>
                    <td className="num">{humanSize(Number(r.staging))}</td>
                    <td className="num">{r.files}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </>
        )}
      </Loaded>
      <h3>Задачи</h3>
      <Loaded {...jobs}>
        {(list) =>
          list.length === 0 ? (
            <Empty>Задач нет.</Empty>
          ) : (
            <table className="grid">
              <thead>
                <tr>
                  <th className="num">#</th>
                  <th>Операция</th>
                  <th>Репозиторий</th>
                  <th>Цель</th>
                  <th>Состояние</th>
                  <th className="num">мс</th>
                  <th>Сообщение</th>
                </tr>
              </thead>
              <tbody>
                {[...list].reverse().slice(0, 100).map((j) => (
                  <tr key={j.id}>
                    <td className="num">{j.id}</td>
                    <td>{j.kind}</td>
                    <td>{j.repository}</td>
                    <td className="mono small">{j.target}</td>
                    <td>{workBadge(j.state)}</td>
                    <td className="num">{j.duration_ms}</td>
                    <td className={j.state === "failed" ? "error-text small" : "muted small"}>
                      {j.code ? `${j.code}: ` : ""}
                      {j.message}
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          )
        }
      </Loaded>
      <h3>Текущий пользователь</h3>
      <KeyValue
        rows={[
          ["Пользователь", who.user],
          ["Метод входа", who.method],
          ["Роли", who.roles.join(", ") || "—"],
          ["Группы", who.groups.join(", ") || "—"],
        ]}
      />
      <p className="hint">
        Раздача пакетов выполняется nginx напрямую из файловой системы и не зависит от состояния repoctld.
      </p>
    </div>
  );
}
