import { useMemo, useState } from "react";
import { useApp, useAsync } from "../app";
import { Empty, Loaded } from "../components";

interface Layout {
  nodes: { id: string; x: number; y: number; layer: number }[];
  edges: [string, string][];
  width: number;
  height: number;
}

/** "a -> b" lines into edges. */
export function parseEdges(text: string): [string, string][] {
  return text
    .split("\n")
    .map((l) => l.split(" -> "))
    .filter((p): p is [string, string] => p.length === 2 && !!p[0] && !!p[1])
    .map(([a, b]) => [a.trim(), b.trim()]);
}

/**
 * Longest-path layering: a package sits one column right of everything it
 * depends on. Cycles are cut by a visit guard.
 */
export function layout(edges: [string, string][], extra: string[] = []): Layout {
  const ids = new Set<string>(extra);
  edges.forEach(([a, b]) => (ids.add(a), ids.add(b)));
  const deps = new Map<string, string[]>();
  edges.forEach(([a, b]) => deps.set(a, [...(deps.get(a) ?? []), b]));
  const layer = new Map<string, number>();
  const visiting = new Set<string>();
  const depth = (id: string): number => {
    const known = layer.get(id);
    if (known !== undefined) return known;
    if (visiting.has(id)) return 0;
    visiting.add(id);
    const d = Math.max(-1, ...(deps.get(id) ?? []).map(depth)) + 1;
    visiting.delete(id);
    layer.set(id, d);
    return d;
  };
  [...ids].sort().forEach(depth);
  const columns = new Map<number, string[]>();
  [...ids].sort().forEach((id) => {
    const l = layer.get(id) ?? 0;
    columns.set(l, [...(columns.get(l) ?? []), id]);
  });
  const colW = 210;
  const rowH = 46;
  const nodes: Layout["nodes"] = [];
  let maxRows = 0;
  columns.forEach((list, l) => {
    maxRows = Math.max(maxRows, list.length);
    list.forEach((id, i) => nodes.push({ id, layer: l, x: 20 + l * colW, y: 20 + i * rowH }));
  });
  return { nodes, edges, width: 40 + columns.size * colW, height: 40 + maxRows * rowH };
}

export default function Graph({ repo }: { repo: string }) {
  const { api, fail } = useApp();
  const text = useAsync(() => api.graph(repo, "text"), [repo]);
  const list = useAsync(() => api.list(repo), [repo]);
  const [focus, setFocus] = useState<string | null>(null);
  const g = useMemo(() => {
    const names = [...new Set((list.data ?? []).filter((r) => r.state === "enabled").map((r) => r.name))];
    return layout(parseEdges(text.data ?? ""), names);
  }, [text.data, list.data]);
  const pos = new Map(g.nodes.map((n) => [n.id, n]));

  const download = async () => {
    try {
      const dot = await api.graph(repo, "dot");
      const a = document.createElement("a");
      a.href = URL.createObjectURL(new Blob([dot], { type: "text/vnd.graphviz" }));
      a.download = `${repo}.dot`;
      a.click();
      URL.revokeObjectURL(a.href);
    } catch (e) {
      fail(e);
    }
  };

  return (
    <Loaded {...text}>
      {() =>
        g.nodes.length === 0 ? (
          <Empty>В репозитории нет пакетов.</Empty>
        ) : (
          <>
            <div className="toolbar">
              <span className="muted">
                {g.nodes.length} пакетов, {g.edges.length} зависимостей внутри репозитория. Слева — базовые пакеты,
                справа — зависящие от них. Нажмите на пакет, чтобы выделить связи.
              </span>
              <button className="btn btn-small" onClick={download}>Скачать .dot</button>
            </div>
            <div className="graph-wrap">
              <svg width={g.width} height={g.height} className="graph">
                <defs>
                  <marker id="arrow" viewBox="0 0 10 10" refX="10" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
                    <path d="M0,0 L10,5 L0,10 z" className="arrow" />
                  </marker>
                </defs>
                {g.edges.map(([a, b]) => {
                  const s = pos.get(a);
                  const t = pos.get(b);
                  if (!s || !t) return null;
                  const hot = focus === a || focus === b;
                  // edge from dependent (right) to dependency (left)
                  const x1 = s.x;
                  const y1 = s.y + 15;
                  const x2 = t.x + 170;
                  const y2 = t.y + 15;
                  const mx = (x1 + x2) / 2;
                  return (
                    <path
                      key={`${a}->${b}`}
                      d={`M${x1},${y1} C${mx},${y1} ${mx},${y2} ${x2},${y2}`}
                      className={hot ? "edge hot" : focus ? "edge dim" : "edge"}
                      markerEnd="url(#arrow)"
                    />
                  );
                })}
                {g.nodes.map((n) => (
                  <g
                    key={n.id}
                    transform={`translate(${n.x},${n.y})`}
                    className={focus === n.id ? "node hot" : "node"}
                    onClick={() => setFocus(focus === n.id ? null : n.id)}
                  >
                    <rect width={170} height={30} rx={6} />
                    <text x={10} y={20}>
                      {n.id.length > 22 ? `${n.id.slice(0, 21)}…` : n.id}
                    </text>
                    <title>{n.id}</title>
                  </g>
                ))}
              </svg>
            </div>
          </>
        )
      }
    </Loaded>
  );
}
