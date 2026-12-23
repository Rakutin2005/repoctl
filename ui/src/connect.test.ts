import { describe, expect, it } from "vitest";
import { connectSnippets, hostOf, installCommand, repoUrl, safeId, shq } from "./connect";

describe("repoUrl", () => {
  it("uses the repoctlws template", () => {
    expect(repoUrl("el9", "https://{name}.repo.srv.int/", "ui")).toBe("https://el9.repo.srv.int/");
  });
  it("falls back to <name>.<ui host>", () => {
    expect(repoUrl("el9", null, "repo.srv.int")).toBe("https://el9.repo.srv.int/");
  });
  it("always ends with a slash", () => {
    expect(repoUrl("x", "https://{name}.h", "")).toBe("https://x.h/");
  });
});

describe("shell safety", () => {
  it("single-quotes values", () => {
    expect(shq("a'b")).toBe(`'a'\\''b'`);
  });
  it("sanitises identifiers", () => {
    expect(safeId("a b;rm -rf/")).toBe("a-b-rm--rf-");
  });
  it("extracts hosts", () => {
    expect(hostOf("https://images.repo.srv.int/")).toBe("images.repo.srv.int");
  });
});

const url = "https://el9.repo.srv.int/";

describe("rpm", () => {
  const s = connectSnippets({ name: "el9", format: "rpm", url, attrs: {} })[0]!.script;
  it("writes a .repo file", () => {
    expect(s).toContain("/etc/yum.repos.d/el9.repo");
    expect(s).toContain("baseurl=https://el9.repo.srv.int/");
    expect(s).toContain("gpgcheck=0");
    expect(s).toContain("dnf makecache --repo=el9");
  });
  it("uses a quoted heredoc (no expansion)", () => {
    expect(s).toContain("<<'EOF'");
  });
});

describe("deb", () => {
  const input = {
    name: "bookworm",
    format: "deb",
    url: "https://bookworm.repo.srv.int/",
    attrs: { distribution: "bookworm", component: "main contrib", architectures: "amd64 arm64" },
  };
  it("deb822 by default", () => {
    const s = connectSnippets(input)[0]!.script;
    expect(s).toContain("/etc/apt/sources.list.d/bookworm.sources");
    expect(s).toContain("Suites: bookworm");
    expect(s).toContain("Components: main contrib");
    expect(s).toContain("Architectures: amd64 arm64");
    expect(s).toContain("Trusted: yes");
    expect(s).toContain("apt-get update");
  });
  it("one-line style", () => {
    const s = connectSnippets(input, { debStyle: "list" })[0]!.script;
    expect(s).toContain(
      "'deb [trusted=yes arch=amd64,arm64] https://bookworm.repo.srv.int/ bookworm main contrib'",
    );
  });
  it("defaults suite and component", () => {
    const s = connectSnippets({ ...input, attrs: {} })[0]!.script;
    expect(s).toContain("Suites: stable");
    expect(s).toContain("Components: main");
  });
});

describe("pacman", () => {
  const s = connectSnippets({
    name: "internal",
    format: "pacman",
    url: "https://internal.repo.srv.int/",
    attrs: { db_name: "custom" },
  })[0]!.script;
  it("adds a section once, keeps $arch literal", () => {
    expect(s).toContain("grep -q '^\\[custom\\]' /etc/pacman.conf");
    expect(s).toContain("[custom]");
    expect(s).toContain("Server = https://internal.repo.srv.int/os/$arch");
    expect(s).toContain("<<'EOF'");
    expect(s).toContain("pacman -Sy");
  });
});

describe("docker", () => {
  it("pulls from the repository host and can trust a CA", () => {
    const s = connectSnippets(
      { name: "images", format: "docker", url: "https://images.repo.srv.int/", attrs: {} },
      { caUrl: "https://repo.srv.int/ca.crt", caSha256: "AB12" },
    )[0]!.script;
    expect(s).toContain("docker pull images.repo.srv.int/<image>:<tag>");
    expect(s).toContain("/etc/docker/certs.d/images.repo.srv.int");
    expect(s).toContain("'ab12  /tmp/repoctl-ca.crt' | sha256sum -c -");
  });
});

describe("CA trust for system package managers", () => {
  it("verifies the fingerprint before installing", () => {
    const s = connectSnippets(
      { name: "el9", format: "rpm", url, attrs: {} },
      { caUrl: "https://repo.srv.int/ca.crt", caSha256: "ff" },
    )[0]!.script;
    const verify = s.indexOf("sha256sum -c");
    const install = s.indexOf("update-ca-trust");
    expect(verify).toBeGreaterThan(0);
    expect(install).toBeGreaterThan(verify);
  });
});

describe("installCommand", () => {
  it("per format", () => {
    expect(installCommand("rpm", url, "tool", "1.0-1")).toBe("sudo dnf install 'tool-1.0-1'");
    expect(installCommand("deb", url, "tool", "1.0-1")).toBe("sudo apt-get install 'tool=1.0-1'");
    expect(installCommand("pacman", url, "tool")).toBe("sudo pacman -S 'tool'");
    expect(installCommand("docker", "https://images.repo.srv.int/", "app", "2.0")).toBe(
      "docker pull images.repo.srv.int/app:2.0",
    );
  });
});
