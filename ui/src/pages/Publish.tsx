import { href, useApp, useAsync } from "../app";
import { CopyBlock, Empty, Loaded, formatBadge } from "../components";
import { artifactOf, publishSnippets, uploadUrl } from "../publish";
import type { PublishTarget } from "../publish";

function apiBase(): string {
  return `${window.location.origin}/api/v1`;
}

function uiLink(repo: string): string {
  return `${window.location.origin}/${href("repos", repo, "publish")}`;
}

/** Who may upload: shown on both the overview and the repository tab. */
function Rules() {
  const { who, can } = useApp();
  return (
    <div className="callout">
      <strong>Кто может загружать:</strong> роли <code>maintainer</code> и <code>admin</code> (ACL может ограничить
      отдельные репозитории, например <code>prod-*</code>). Для CI заведите отдельную учётную запись или OAuth-клиент
      и храните пароль/токен в секретах CI. Вы вошли как <code>{who.user}</code>:{" "}
      {can("maintainer") ? "загрузка разрешена" : "только чтение — обратитесь к администратору"}.
    </div>
  );
}

/** Repository tab: everything needed to publish into this one repository. */
export function RepoPublish({ repo, format }: { repo: string; format: string }) {
  const { urlFor } = useApp();
  const target: PublishTarget = { name: repo, format, api: apiBase(), repoUrl: urlFor(repo), uiUrl: uiLink(repo) };
  const a = artifactOf(format);
  return (
    <div className="publish">
      <Rules />
      <table className="kv">
        <tbody>
          <tr>
            <th>Куда загружать (REST)</th>
            <td>
              <code>PUT {uploadUrl(target)}&lt;файл&gt;</code>
            </td>
          </tr>
          <tr>
            <th>Что загружать</th>
            <td>
              <code>{a.glob}</code> {a.hint && <span className="muted">— {a.hint}</span>}
            </td>
          </tr>
          <tr>
            <th>Откуда устанавливают</th>
            <td>
              <a href={urlFor(repo)} target="_blank" rel="noreferrer">
                {urlFor(repo)}
              </a>{" "}
              <span className="muted">(вкладка «Подключение»)</span>
            </td>
          </tr>
          <tr>
            <th>Ссылка на эту инструкцию</th>
            <td>
              <a href={uiLink(repo)}>{uiLink(repo)}</a>
            </td>
          </tr>
        </tbody>
      </table>
      {publishSnippets(target).map((s) => (
        <div key={s.id}>
          <h4>{s.title}</h4>
          {s.note && <p className="hint">{s.note}</p>}
          <CopyBlock text={s.script} label={`${s.title} → ${repo}`} />
        </div>
      ))}
    </div>
  );
}

/** Overview for the whole team: which repository takes what, and how. */
export default function PublishPage() {
  const { api, urlFor } = useApp();
  const repos = useAsync(() => api.repos(), []);
  return (
    <div className="page">
      <div className="page-head">
        <h2>Публикация пакетов</h2>
      </div>
      <p>
        Пакеты загружаются в репозиторий через REST API (CI/CD, curl) или командой <code>repoctl upload</code> на
        сервере. После загрузки метаданные обновляются автоматически, и пакет сразу доступен клиентам по адресу
        репозитория. Выберите репозиторий, чтобы получить готовые команды и шаблоны для GitLab CI, GitHub Actions и
        Jenkins.
      </p>
      <Rules />
      <Loaded {...repos}>
        {(list) =>
          list.length === 0 ? (
            <Empty>Репозиториев нет.</Empty>
          ) : (
            <table className="grid">
              <thead>
                <tr>
                  <th>Репозиторий</th>
                  <th>Формат</th>
                  <th>Файлы</th>
                  <th>Загрузка (REST)</th>
                  <th>Установка</th>
                  <th />
                </tr>
              </thead>
              <tbody>
                {list.map((r) => {
                  const t: PublishTarget = { name: r.name, format: r.format, api: apiBase(), repoUrl: urlFor(r.name), uiUrl: uiLink(r.name) };
                  return (
                    <tr key={r.name}>
                      <td>
                        <a href={href("repos", r.name)}>
                          <strong>{r.name}</strong>
                        </a>
                      </td>
                      <td>{formatBadge(r.format)}</td>
                      <td className="mono small">{artifactOf(r.format).glob}</td>
                      <td className="mono small">
                        <span className="copyable" title="скопировать" onClick={() => navigator.clipboard?.writeText(uploadUrl(t))}>
                          {uploadUrl(t)}
                        </span>
                      </td>
                      <td className="small">
                        <a href={urlFor(r.name)} target="_blank" rel="noreferrer">
                          {urlFor(r.name)}
                        </a>
                      </td>
                      <td className="right">
                        <a className="btn btn-small" href={href("repos", r.name, "publish")}>
                          Инструкция
                        </a>
                      </td>
                    </tr>
                  );
                })}
              </tbody>
            </table>
          )
        }
      </Loaded>
    </div>
  );
}
