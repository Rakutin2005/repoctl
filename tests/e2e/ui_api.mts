// Drives the real UI API client (ui/src/api.ts) against nginx -> repoctlws -> repoctld.
//   node --experimental-transform-types tests/e2e/ui_api.mts <base-url> <user> <password> <deb-file>
import { readFileSync } from "node:fs";
import { Api, many, one } from "../../ui/src/api.ts";
import { connectSnippets, repoUrl } from "../../ui/src/connect.ts";
import { publishSnippets } from "../../ui/src/publish.ts";
import { execFileSync } from "node:child_process";

const [base, user, pass, debFile] = process.argv.slice(2) as [string, string, string, string];
let unauthorized = 0;
const api = new Api({ kind: "basic", user, secret: pass }, () => unauthorized++, `${base}/api/v1`);
const fails: string[] = [];
const check = (name: string, ok: boolean) => {
  console.log(`${ok ? "ok  " : "FAIL"} - ${name}`);
  if (!ok) fails.push(name);
};

const who = await api.whoami();
check("whoami via nginx", who.user === user && who.roles.includes("admin"));
const cfg = await api.config();
check("config repo_url", cfg.repo_url === "https://{name}.repo.test/");
check("repoUrl() from template", repoUrl("el9", cfg.repo_url, "x") === "https://el9.repo.test/");
const info = await api.info();
check("info lists modules", many(info, "module").includes("deb"));

await api.createRepo("uitest", "deb", { distribution: "trixie", architectures: "amd64" });
const repos = await api.repos();
check("created repo listed", repos.some((r) => r.name === "uitest"));

// upload through fetch (the browser uses XHR for progress; same endpoint)
const res = await api.raw("PUT", `/repos/uitest/packages/${debFile.split("/").pop()}`, readFileSync(debFile), "application/octet-stream");
check("upload through nginx proxy", res.status === 200);
const rows = await api.list("uitest");
const pkg = rows[0]!;
check("list after upload", rows.length === 1 && pkg.state === "enabled");
const show = await api.show("uitest", pkg.name, pkg.version);
check("show has relations as arrays", Array.isArray(show.requires) || typeof show.requires === "string");
check("show sha256", one(show, "attr.file.sha256").length === 64);
check("files", (await api.files("uitest", pkg.name, pkg.version)).length > 0);
check("deps", Array.isArray(await api.deps("uitest", pkg.name, pkg.version)));
check("next version", (await api.nextVersion("uitest", pkg.name, "release")).length > 0);
await api.alias("uitest", pkg.name, "stable", pkg.version);
check("alias visible", (await api.list("uitest", pkg.name)).some((r) => r.version === "stable"));
await api.setEnabled("uitest", pkg.name, pkg.version, false);
check("disable", (await api.list("uitest")).some((r) => r.state === "disabled"));
await api.setEnabled("uitest", pkg.name, pkg.version, true);
check("graph text", typeof (await api.graph("uitest", "text")) === "string");
check("summary", (await api.summary("uitest")).includes("packages:"));
check("search", (await api.search(pkg.name)).some((r) => r.repository === "uitest"));
const page = await api.names("uitest", "", 0, 10);
check("names: one row per package", page.total === 1 && page.rows[0]!.name === pkg.name && page.rows[0]!.versions === "1");
check("names: glob filter", (await api.names("uitest", "no-such-*")).total === 0);
check("status from main thread", ["running", "loading"].includes(one(await api.status(), "state")));
check("jobs history", (await api.jobs("uitest")).some((j) => j.kind === "register" && j.state === "done"));
// api.upload uses XHR (browser only); the async path is exercised through fetch
const ares = await api.raw("PUT", `/repos/uitest/packages/${debFile.split("/").pop()}?force=1&async=1`, readFileSync(debFile), "application/octet-stream");
const aenv = (await ares.json()) as { data?: Record<string, string> };
check("async upload -> 202", ares.status === 202 && !!aenv.data?.job);
check("job wait -> done", one(await api.job(aenv.data!.job!, true), "state") === "done");
const repoInfo = await api.repo("uitest");
const script = connectSnippets({ name: "uitest", format: "deb", url: repoUrl("uitest", cfg.repo_url, ""), attrs: { distribution: one(repoInfo, "attr.distribution") } })[0]!.script;
check("connect snippet uses repo attrs", script.includes("Suites: trixie") && script.includes("https://uitest.repo.test/"));

// 1.3.0 migration
await api.createRepo("uitest2", "deb", { distribution: "trixie", architectures: "amd64" });
const mig = await api.migrate("uitest", pkg.name, "uitest2", { version: pkg.version });
check("migrate copies into uitest2", mig.length === 1 && mig[0]!.state === "ok" && (await api.list("uitest2", pkg.name)).length === 1);
await api.deleteRepo("uitest2", true);
// 1.4.0 editor
const edited = await api.edit("uitest", pkg.name, pkg.version, { summary: "edited in the UI", requires: ["libc6 (>= 2.31)"] });
check("edit returns the stored version", one(edited, "version") === pkg.version);
const after = await api.show("uitest", pkg.name, pkg.version);
check("edit visible in show", one(after, "summary") === "edited in the UI" && many(after, "requires").some((r) => r.startsWith("libc6")));
// 1.5.0 groups
await api.setGroup("uitest", "kit", { type: "meta", name: "Kit", packages: [pkg.name] });
const gl = await api.groups("uitest");
check("meta group listed", gl.length === 1 && gl[0]!.type === "meta" && gl[0]!.present === "1");
check("names filtered by group", (await api.names("uitest", "", 0, 0, "kit")).total === 1);
check("repos count groups", (await api.repos()).find((r) => r.name === "uitest")?.groups === "1");
await api.setGroup("uitest", "kit", { add: ["not-here"] });
check("member change bumps meta version", (await api.groups("uitest"))[0]!.version === "2");
await api.deleteGroup("uitest", "kit");
check("group deleted", (await api.groups("uitest")).length === 0);
// 1.6.0 disk usage
const u = await api.usage();
check("usage: used, size, avail", u.used > 0 && u.size > 0 && u.avail > 0 && u.repos.some((r) => r.repository === "uitest"));
// 1.6.2 publish instructions: the curl snippet really uploads through nginx
const t = { name: "uitest", format: "deb", api: `${base}/api/v1`, repoUrl: "", uiUrl: "" };
const debName = debFile.split("/").pop()!;
const curl = publishSnippets(t)[0]!.script
  .replace(/^export .*$/m, "")
  .replaceAll("tool_1.2-1_amd64.deb", debName)
  .replace(/'(\S+)'\n$/, "'$1?force=1'\n");
let published = false;
try {
  execFileSync("bash", ["-c", curl.replace("curl -fsS", "curl -fsS -o /dev/null")], {
    cwd: debFile.slice(0, debFile.length - debName.length),
    env: { ...process.env, REPOCTL_USER: user, REPOCTL_PASSWORD: pass },
    stdio: "pipe",
  });
  published = true;
} catch (e) {
  console.log(curl, String((e as { stderr?: Buffer }).stderr ?? e));
}
check("publish snippet (curl) uploads through nginx", published);
console.log(`SNIPPET_PKG=${pkg.name}`);
await api.deleteRepo("uitest", true);
check("repo deleted", !(await api.repos()).some((r) => r.name === "uitest"));
check("no 401 callbacks", unauthorized === 0);
process.exit(fails.length ? 1 : 0);
