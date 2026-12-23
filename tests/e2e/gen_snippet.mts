// Print the UI-generated client setup script for one repository.
//   node --experimental-transform-types gen_snippet.mts <name> <format> <url-template> [k=v...]
import { connectSnippets, repoUrl } from "../../ui/src/connect.ts";
const [name, format, template, ...kv] = process.argv.slice(2) as [string, string, string, ...string[]];
const attrs = Object.fromEntries(kv.map((p) => p.split("=", 2) as [string, string]));
process.stdout.write(connectSnippets({ name, format, url: repoUrl(name, template, ""), attrs })[0]!.script);
