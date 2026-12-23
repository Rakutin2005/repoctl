import { execFileSync } from "node:child_process";
import { describe, expect, it } from "vitest";
import { artifactOf, publishSnippets, shq, uploadUrl } from "./publish";
import type { PublishTarget } from "./publish";

const base: PublishTarget = {
  name: "el9",
  format: "rpm",
  api: "https://repo.example/api/v1/",
  repoUrl: "https://el9.repo.example/",
  uiUrl: "https://repo.example/#/repos/el9",
};

describe("publish instructions", () => {
  it("builds the upload URL without a double slash", () => {
    expect(uploadUrl(base)).toBe("https://repo.example/api/v1/repos/el9/packages/");
    expect(uploadUrl(base, "a.rpm", "?async=1")).toBe("https://repo.example/api/v1/repos/el9/packages/a.rpm?async=1");
  });

  it("quotes for bash", () => {
    expect(shq("it's")).toBe(`'it'\\''s'`);
  });

  it("knows the artifact of every format", () => {
    expect(artifactOf("deb").glob).toBe("*.deb");
    expect(artifactOf("pacman").glob).toBe("*.pkg.tar.zst");
    expect(artifactOf("docker").hint).toContain("docker save");
  });

  it("covers curl, async, token, CLI and three CI systems", () => {
    const ids = publishSnippets(base).map((s) => s.id);
    expect(ids).toEqual(["curl", "async", "token", "cli", "gitlab", "github", "jenkins", "release"]);
  });

  it("docker instructions save the image first", () => {
    const curl = publishSnippets({ ...base, name: "images", format: "docker" })[0]!;
    expect(curl.script).toContain("docker save -o app-1.2.tar app:1.2");
    expect(curl.script).toContain("/repos/images/packages/");
  });

  it("every bash snippet is valid bash", () => {
    for (const fmt of ["rpm", "deb", "pacman", "docker"]) {
      for (const s of publishSnippets({ ...base, format: fmt }).filter((x) => x.lang === "bash")) {
        expect(() => execFileSync("bash", ["-n"], { input: s.script })).not.toThrow();
      }
    }
  });
});
