import { useState } from "react";
import type { GroupRow } from "../api";
import { href, useApp, useAsync } from "../app";
import { ActionButton, Badge, Empty, Loaded } from "../components";

/** What a meta group becomes for the clients of this format. */
export function metaHint(format: string, id: string): string {
  switch (format) {
    case "rpm":
      return `comps.xml в repodata: dnf groupinstall ${id} (или dnf install @${id})`;
    case "deb":
      return `мета-пакет groups/${id}/: apt install ${id}`;
    case "pacman":
      return `мета-пакет в группе ${id}: pacman -S ${id}`;
    default:
      return "для этого формата мета-группы не поддерживаются: используйте смысловую группу";
  }
}

function words(s: string): string[] {
  return s.split(/[\s,]+/).filter(Boolean);
}

function GroupForm({ repo, format, group, onDone }: { repo: string; format: string; group?: GroupRow; onDone: () => void }) {
  const { api } = useApp();
  const [id, setId] = useState(group?.id ?? "");
  const [type, setType] = useState<"meta" | "semantic">(group?.type ?? (format === "docker" ? "semantic" : "meta"));
  const [name, setName] = useState(group?.name && group.name !== group.id ? group.name : "");
  const [description, setDescription] = useState(group?.description ?? "");
  const [members, setMembers] = useState(group ? words(group.packages).join("\n") : "");
  const names = useAsync(() => api.names(repo, "", 0, 0), [repo]);
  const chosen = words(members);
  return (
    <div className="form two-col">
      <div>
        <label>
          Идентификатор
          <input value={id} disabled={!!group} placeholder="web-stack" onChange={(e) => setId(e.target.value.toLowerCase())} />
          <span className="hint">a–z, 0–9 и . _ + -; для мета-группы это имя группы/мета-пакета у клиента</span>
        </label>
        <label>
          Тип
          <select value={type} onChange={(e) => setType(e.target.value as "meta" | "semantic")}>
            <option value="meta" disabled={format === "docker"}>
              мета-группа — ставится одной командой
            </option>
            <option value="semantic">смысловая — только для людей и поиска</option>
          </select>
          <span className="hint">{type === "meta" ? metaHint(format, id || "<id>") : "в метаданные репозитория не попадает"}</span>
        </label>
        <label>
          Название
          <input value={name} placeholder={id} onChange={(e) => setName(e.target.value)} />
        </label>
        <label>
          Описание
          <textarea rows={3} value={description} onChange={(e) => setDescription(e.target.value)} />
        </label>
      </div>
      <div>
        <label>
          Пакеты группы (по одному на строку)
          <textarea rows={8} className="mono small" value={members} onChange={(e) => setMembers(e.target.value)} />
        </label>
        <Loaded {...names}>
          {(p) => (
            <label>
              Добавить из репозитория
              <select
                value=""
                onChange={(e) => e.target.value && setMembers([...chosen, e.target.value].join("\n"))}
              >
                <option value="">— пакет —</option>
                {p.rows
                  .filter((r) => !chosen.includes(r.name))
                  .map((r) => (
                    <option key={r.name} value={r.name}>
                      {r.name}
                    </option>
                  ))}
              </select>
            </label>
          )}
        </Loaded>
        <div className="actions spaced">
          <ActionButton
            label={group ? "Сохранить" : "Создать группу"}
            disabled={!id}
            run={async () => {
              const r = await api.setGroup(repo, id, { type, name, description, packages: chosen });
              onDone();
              return r;
            }}
          />
          <button className="btn" onClick={onDone}>
            Отмена
          </button>
        </div>
      </div>
    </div>
  );
}

export default function Groups({ repo, format }: { repo: string; format: string }) {
  const { api, can } = useApp();
  const groups = useAsync(() => api.groups(repo), [repo]);
  const [editing, setEditing] = useState<string | null>(null);
  const list = groups.data ?? [];
  const meta = list.filter((g) => g.type === "meta").length;
  return (
    <>
      <p className="hint">
        <strong>Мета-группа</strong> устанавливается клиентом одной командой ({metaHint(format, "<id>")}).{" "}
        <strong>Смысловая</strong> группа только объединяет пакеты в интерфейсе и поиске. Группы хранятся в
        конфигурации (<code>repos.d/{repo}.groups.conf</code>), а не в файлах состояния. При изменении состава версия
        мета-группы увеличивается, и клиенты получают обновление.
      </p>
      {can("maintainer") && editing === null && (
        <div className="toolbar">
          <button className="btn" onClick={() => setEditing("")}>
            + Группа
          </button>
          <span className="muted">
            {list.length} групп ({meta} мета, {list.length - meta} смысловых)
          </span>
        </div>
      )}
      {editing === "" && <GroupForm repo={repo} format={format} onDone={() => setEditing(null)} />}
      <Loaded {...groups}>
        {(rows) =>
          rows.length === 0 ? (
            editing === null && <Empty>Групп нет.</Empty>
          ) : (
            <table className="grid">
              <thead>
                <tr>
                  <th>Группа</th>
                  <th>Тип</th>
                  <th className="num">Пакетов</th>
                  <th>Состав</th>
                  <th />
                </tr>
              </thead>
              <tbody>
                {rows.map((g) =>
                  editing === g.id ? (
                    <tr key={g.id}>
                      <td colSpan={5}>
                        <GroupForm repo={repo} format={format} group={g} onDone={() => setEditing(null)} />
                      </td>
                    </tr>
                  ) : (
                    <tr key={g.id}>
                      <td>
                        <strong>{g.name}</strong>
                        {g.name !== g.id && <span className="mono muted small"> {g.id}</span>}
                        {g.description && <div className="muted small">{g.description}</div>}
                      </td>
                      <td>
                        {g.type === "meta" ? <Badge kind="ok">мета · v{g.version}</Badge> : <Badge>смысловая</Badge>}
                      </td>
                      <td className="num">
                        {g.present}
                        {g.present !== g.size && <span className="muted"> / {g.size}</span>}
                      </td>
                      <td className="small">
                        {words(g.packages).map((p) => (
                          <a key={p} className="chip" href={href("repos", repo) + `?group=${encodeURIComponent(g.id)}`}>
                            {words(g.missing).includes(p) ? <s title="пакета нет в репозитории">{p}</s> : p}
                          </a>
                        ))}
                      </td>
                      <td className="right nowrap">
                        {can("maintainer") && g.editable === "yes" && (
                          <>
                            <button className="btn btn-small" onClick={() => setEditing(g.id)}>
                              Изменить
                            </button>{" "}
                            <ActionButton
                              small
                              danger
                              label="Удалить"
                              confirm={`Удалить группу ${g.id}?${g.type === "meta" ? " Мета-пакет исчезнет из репозитория." : ""}`}
                              run={() => api.deleteGroup(repo, g.id)}
                            />
                          </>
                        )}
                        {g.editable !== "yes" && <span className="muted small" title="задана в основном конфиге">только чтение</span>}
                      </td>
                    </tr>
                  ),
                )}
              </tbody>
            </table>
          )
        }
      </Loaded>
    </>
  );
}
