// Upload ("publish") instructions for one repository: what DevOps and the
// rest of the team copy into a shell or a CI pipeline. Pure functions, unit
// tested in publish.test.ts.

export interface PublishTarget {
  name: string; // repository
  format: string; // rpm | deb | pacman | docker | ...
  api: string; // absolute REST base, e.g. https://repo.example/api/v1
  repoUrl: string; // public URL of the repository (nginx)
  uiUrl: string; // link to the repository in the web UI
}

export interface PublishSnippet {
  id: string;
  title: string;
  note?: string;
  lang: "bash" | "yaml" | "groovy";
  script: string;
}

/** File the format expects and how it is produced. */
export function artifactOf(format: string): { glob: string; example: string; hint: string } {
  switch (format) {
    case "rpm":
      return { glob: "*.rpm", example: "tool-1.2-1.el9.x86_64.rpm", hint: "rpmbuild -bb tool.spec" };
    case "deb":
      return { glob: "*.deb", example: "tool_1.2-1_amd64.deb", hint: "dpkg-buildpackage -b" };
    case "pacman":
      return { glob: "*.pkg.tar.zst", example: "tool-1.2-1-x86_64.pkg.tar.zst", hint: "makepkg" };
    case "docker":
      return { glob: "*.tar", example: "app-1.2.tar", hint: "docker save -o app-1.2.tar app:1.2" };
    default:
      return { glob: "*", example: "artifact.bin", hint: "" };
  }
}

/** Single-quote for bash. */
export function shq(s: string): string {
  return `'${s.replace(/'/g, `'\\''`)}'`;
}

export function uploadUrl(t: PublishTarget, file = "", query = ""): string {
  return `${t.api.replace(/\/+$/, "")}/repos/${encodeURIComponent(t.name)}/packages/${file}${query}`;
}

export function publishSnippets(t: PublishTarget): PublishSnippet[] {
  const a = artifactOf(t.format);
  const url = uploadUrl(t);
  const auth = `-u "$REPOCTL_USER:$REPOCTL_PASSWORD"`;
  const docker = t.format === "docker";
  const out: PublishSnippet[] = [];

  out.push({
    id: "curl",
    title: "curl (любая машина, CI)",
    note:
      "Файл передаётся потоком; имя файла — последняя часть адреса. Ответ приходит после регистрации " +
      "пакета и обновления метаданных. Добавьте ?force=1, чтобы заменить уже загруженный файл той же версии.",
    lang: "bash",
    script:
      `export REPOCTL_USER=ci REPOCTL_PASSWORD='***'   # учётная запись с ролью maintainer\n` +
      (docker ? `docker save -o ${a.example} app:1.2\n` : "") +
      `curl -fsS ${auth} -T ${a.example} ${shq(uploadUrl(t, a.example))}\n`,
  });
  out.push({
    id: "async",
    title: "Без ожидания регистрации (большие файлы, очередь)",
    note: "Ответ 202 с номером задачи сразу после приёма файла; дождаться можно по /jobs/<id>?wait=1.",
    lang: "bash",
    script:
      `job=$(curl -fsS ${auth} -T ${a.example} \\\n  ${shq(uploadUrl(t, a.example, "?async=1"))} \\\n` +
      `  | python3 -c 'import json,sys;print(json.load(sys.stdin)["data"]["job"])')\n` +
      `curl -fsS ${auth} "${t.api.replace(/\/+$/, "")}/jobs/$job?wait=1"\n`,
  });
  out.push({
    id: "token",
    title: "OAuth / токен вместо пароля",
    lang: "bash",
    script: `curl -fsS -H "Authorization: Bearer $REPOCTL_TOKEN" -T ${a.example} ${shq(uploadUrl(t, a.example))}\n`,
  });
  out.push({
    id: "cli",
    title: "repoctl на сервере репозиториев",
    note: "Через сокет repoctld; пользователь должен входить в группу repoctl.",
    lang: "bash",
    script:
      `repoctl upload ${t.name} ./${a.example}\n` +
      `repoctl list ${t.name} --pattern '${docker ? "app" : "tool"}*'\n`,
  });
  out.push({
    id: "gitlab",
    title: "GitLab CI",
    note: "REPOCTL_USER / REPOCTL_PASSWORD — masked-переменные проекта или группы.",
    lang: "yaml",
    script:
      `publish:${t.name}:\n` +
      `  stage: deploy\n` +
      `  image: curlimages/curl:latest\n` +
      `  rules:\n` +
      `    - if: $CI_COMMIT_TAG\n` +
      `  script:\n` +
      `    - |\n` +
      `      for f in ${docker ? "dist/*.tar" : `dist/${a.glob}`}; do\n` +
      `        curl -fsS -u "$REPOCTL_USER:$REPOCTL_PASSWORD" -T "$f" ${shq(url)}"$(basename "$f")"\n` +
      `      done\n`,
  });
  out.push({
    id: "github",
    title: "GitHub Actions",
    lang: "yaml",
    script:
      `- name: Publish to ${t.name}\n` +
      `  env:\n` +
      `    REPOCTL_USER: \${{ secrets.REPOCTL_USER }}\n` +
      `    REPOCTL_PASSWORD: \${{ secrets.REPOCTL_PASSWORD }}\n` +
      `  run: |\n` +
      `    for f in ${docker ? "dist/*.tar" : `dist/${a.glob}`}; do\n` +
      `      curl -fsS -u "$REPOCTL_USER:$REPOCTL_PASSWORD" -T "$f" ${shq(url)}"$(basename "$f")"\n` +
      `    done\n`,
  });
  out.push({
    id: "jenkins",
    title: "Jenkins (Pipeline)",
    lang: "groovy",
    script:
      `stage('Publish to ${t.name}') {\n` +
      `  withCredentials([usernamePassword(credentialsId: 'repoctl', usernameVariable: 'REPOCTL_USER', passwordVariable: 'REPOCTL_PASSWORD')]) {\n` +
      `    sh '''\n` +
      `      for f in ${docker ? "dist/*.tar" : `dist/${a.glob}`}; do\n` +
      `        curl -fsS -u "$REPOCTL_USER:$REPOCTL_PASSWORD" -T "$f" ${shq(url)}"$(basename "$f")"\n` +
      `      done\n` +
      `    '''\n` +
      `  }\n` +
      `}\n`,
  });
  out.push({
    id: "release",
    title: "Версия, алиас и продвижение (testing → stable)",
    note: "Следующая версия для сборки, метка stable и копирование в другой репозиторий того же формата.",
    lang: "bash",
    script:
      `API=${shq(t.api.replace(/\/+$/, ""))}\n` +
      `VERSION=$(curl -fsS ${auth} "$API/repos/${t.name}/packages/tool/next-version?part=patch" \\\n` +
      `  | python3 -c 'import json,sys;print(json.load(sys.stdin)["message"])')\n` +
      `curl -fsS ${auth} -X PUT "$API/repos/${t.name}/packages/tool/aliases/stable?version=$VERSION"\n` +
      `curl -fsS ${auth} -X POST "$API/repos/${t.name}/packages/tool/migrate?to=<repo>&version=$VERSION"\n`,
  });
  return out;
}
