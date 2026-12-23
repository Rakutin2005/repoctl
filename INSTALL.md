# Установка repoctl на сервер

Руководство разворачивает repoctl по схеме:

| Адрес | Что отдаётся | Откуда |
|---|---|---|
| `https://<hostname>/` | Web UI | `/usr/share/repoctl/ui` (статика) |
| `https://<hostname>/api/` | REST API для UI и CI/CD | `repoctlws` на `127.0.0.1:8080` |
| `https://<name>.<hostname>/` | репозиторий `<name>`: пакеты и метаданные | `/var/lib/repoctl/repos/<name>/` |

Далее в примерах `<hostname>` = `repo.srv.int`, то есть репозиторий `el9` доступен по
адресу `https://el9.repo.srv.int/`, а UI — по `https://repo.srv.int/`.

```text
              CI / администратор                       клиенты (dnf, apt, pacman, docker)
                     │ HTTPS                                      │ HTTPS (только чтение)
                     ▼                                            ▼
   nginx ── repo.srv.int ── /api/ ─► repoctlws ─► repoctld     *.repo.srv.int
     │                                (127.0.0.1:8080)  (UNIX-сокет) │
     │                                                  │ пишет      │ читает
     └──────────────── статика UI                       ▼            ▼
                                                /var/lib/repoctl/repos/<name>/
```

nginx отдаёт пакеты прямо из файловой системы: если `repoctld` или `repoctlws` остановлены,
клиенты продолжают скачивать пакеты. Демон нужен только для изменений.

---

## 1. Требования

- Linux x86_64 или aarch64 с systemd: Debian 12+, Ubuntu 22.04+, RHEL/Alma/Rocky 9+.
- nginx 1.18+.
- DNS: записи `repo.srv.int` и `*.repo.srv.int`, указывающие на сервер.
- TLS-сертификат, в SAN которого есть **оба имени**: `repo.srv.int` и `*.repo.srv.int`.
  Wildcard-сертификат на поддомены не покрывает само имя `repo.srv.int`.
- Node.js не нужен: в релизном архиве UI уже собран (`ui/dist`). Node.js 20+ требуется,
  только если вы меняете исходники UI.

### Пакеты для сборки

Debian / Ubuntu:

```sh
sudo apt-get install -y build-essential cmake pkg-config \
    libarchive-dev zlib1g-dev libssl-dev libexpat1-dev libcrypt-dev \
    libpam0g-dev libkrb5-dev nginx
```

RHEL / Alma / Rocky 9:

```sh
sudo dnf install -y gcc make cmake pkgconf-pkg-config \
    libarchive-devel zlib-devel openssl-devel expat-devel libxcrypt-devel \
    pam-devel krb5-devel nginx
```

Если PAM или Kerberos не нужны, их можно не ставить: соберите с `-DREPOCTL_WITH_PAM=OFF` или
`-DREPOCTL_WITH_KERBEROS=OFF`.

---

## 2. Сборка

```sh
sha256sum -c repoctl-1.8.1.tar.gz.sha256        # проверка целостности архива
tar xzf repoctl-1.8.1.tar.gz && cd repoctl-1.8.1

# демон, CLI, шлюз, библиотеки и модули rpm/deb/pacman/docker
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX=/usr \
      -DCMAKE_INSTALL_SYSCONFDIR=/etc \
      -DREPOCTL_MODULE_DIR=/usr/lib/repoctl
cmake --build build -j"$(nproc)"

# Web UI: в архиве уже собран (ui/dist). Пересборка нужна только после правок в ui/src:
# (cd ui && npm ci && npm run build)
```

Необязательная проверка (нужны rpmbuild, dpkg-deb/apt, zstd, docker, nginx):

```sh
ctest --test-dir build --output-on-failure            # модули + демон/CLI + REST
ctest --test-dir build -L ui --output-on-failure      # UI за nginx
(cd ui && npm test)                                   # генератор команд подключения
```

---

## 3. Установка

```sh
sudo cmake --install build        # ставит и ui/dist в /usr/share/repoctl/ui, если он собран
sudo ldconfig
```

Что куда попадает:

| Путь | Содержимое |
|---|---|
| `/usr/sbin/repoctld`, `/usr/sbin/repoctlws`, `/usr/bin/repoctl` | программы |
| `/usr/lib*/libpacklib.so.1`, `/usr/lib*/librepolib.so.1` | библиотеки |
| `/usr/lib/repoctl/lib{rpm,deb,pacman,docker}.so` | модули форматов |
| `/usr/share/repoctl/ui/` | Web UI |
| `/etc/repoctl/repoctld.conf`, `/etc/repoctl/repoctlws.conf`, `/etc/repoctl/repos.d/` | конфигурация |
| `/etc/pam.d/repoctlws` | PAM-сервис для входа системными пользователями |
| `/usr/lib/systemd/system/repoctld.service`, `repoctlws.service` | юниты |
| `/usr/share/doc/repoctl/repoctl.conf` | шаблон nginx |

Пользователи и каталоги:

```sh
sudo useradd --system --home-dir /var/lib/repoctl --shell /usr/sbin/nologin repoctl
sudo useradd --system --no-create-home --shell /usr/sbin/nologin -G repoctl repoctlws

sudo install -d -o repoctl -g repoctl -m 0755 /var/lib/repoctl /var/lib/repoctl/repos
sudo chown repoctl:repoctl /etc/repoctl/repos.d
```

> Не добавляйте пользователя nginx (`www-data` или `nginx`) в группу `repoctl`. Эта группа
> даёт прямой доступ к сокету демона в обход аутентификации. nginx достаточно права
> на чтение `/var/lib/repoctl/repos` (каталоги 0755, файлы 0644, демон создаёт их именно так).

Администраторы, которым нужен `repoctl` на сервере без REST, добавляются в группу `repoctl`:
`sudo usermod -aG repoctl <user>`.

---

## 4. Настройка repoctld

Файл `/etc/repoctl/repoctld.conf`, синтаксис как у nginx. Минимальный вариант:

```nginx
daemon {
    root            /var/lib/repoctl;            # репозитории: /var/lib/repoctl/repos/<name>
    socket          /run/repoctl/repoctld.sock;
    socket_mode     0660;
    socket_group    repoctl;
    max_upload      4g;
    repository_dir  /etc/repoctl/repos.d;        # сюда UI и REST пишут новые репозитории
    workers         4;                           # потоки задач: регистрация, рендер
    max_clients     128;                         # одновременных подключений к сокету
    start_from      auto;                        # auto | metadata | pool
    render_on_start auto;                        # auto | always | never
}

modules {
    rpm     /usr/lib/repoctl/librpm.so;
    deb     /usr/lib/repoctl/libdeb.so;
    pacman  /usr/lib/repoctl/libpacman.so;
    docker  /usr/lib/repoctl/libdocker.so;
}

repository el9      { format rpm; }                                         # el9.repo.srv.int
repository bookworm { format deb; distribution bookworm; component main;
                      architectures amd64 arm64; origin "Example Org"; }    # bookworm.repo.srv.int
repository internal { format pacman; db_name internal; architectures x86_64; }
repository images   { format docker; }                                      # images.repo.srv.int/v2/

include repos.d/*.conf;
```

Правила:

- **Имя репозитория — это поддомен.** Используйте только `a-z`, `0-9` и `-`, например
  `el9`, `bookworm`, `ubuntu-noble`, `alpine-ci`. UI при создании проверяет это сам.
- **Каталог по умолчанию** — `/var/lib/repoctl/repos/<name>`. Директиву `path` указывайте,
  только если сознательно меняете раскладку. Иначе шаблон nginx не найдёт репозиторий.
- **Атрибуты модулей.** Все остальные директивы внутри `repository { }` передаются модулю
  как атрибуты (см. `src/modules/README.md`):
  - deb: `distribution`, `component`, `architectures`, `origin`, `label`, `description`;
  - pacman: `db_name`, `architectures`;
  - rpm: `changelog_limit`.
- **Репозитории из UI.** Те, что созданы через UI, CLI (`repoctl repo-create`) или REST,
  записываются в `/etc/repoctl/repos.d/<name>.conf` и сразу применяются. Удалить через
  UI можно только такие репозитории; заданные в основном файле правятся вручную.

- **Многопоточность.** Главный поток только принимает подключения и сам отвечает на
  `PING`/`STATUS`, поэтому демон отвечает даже под нагрузкой. Загрузки, удаления, алиасы и
  рендер — это задачи, которые выполняют `workers` потоков. Задачи одного репозитория
  объединяются в пакет с одним рендером метаданных. Разные репозитории обрабатываются
  параллельно.
- **Режимы старта (`start_from`).** Откуда берутся записи репозитория при старте:

  | Режим | Что происходит | Когда использовать |
  |---|---|---|
  | `auto` (по умолчанию) | записи из отрисованных метаданных (`repomd.xml`/`primary`, `Packages`, `.db`, `v2/`), сверка с `pool/` по размеру и времени изменения; разбираются только файлы, которых нет в метаданных | обычная работа |
  | `metadata` | только метаданные: при старте не разбирается ни один файл пакета. Файлы, которых нет в метаданных, видны в списке по пути (`unparsed` в `repoctl repo`) и разбираются при следующей генерации метаданных или в `show` | большие репозитории, быстрый старт |
  | `pool` | метаданные игнорируются, разбирается каждый файл `pool/` (полная проверка); метаданные перезаписываются только при расхождениях | после ручных правок, восстановления из бэкапа |

  Режим задаётся в `daemon { }` и может быть переопределён в блоке `repository`.
  Отключённые версии (`*.disabled`) не попадают в метаданные и не разбираются ни в `auto`,
  ни в `metadata`. Полную проверку можно запустить в любой момент без перезапуска:
  `repoctl load <repo|*> pool` (REST `POST /api/v1/repos/<repo>/load?mode=pool`).
  `render_on_start` отдельно решает, перерисовывать ли метаданные после загрузки:
  при `auto` — только если они устарели.

- **Кэш входов (`auth { cache 300; }`).** Вход через PAM/SSSD (kinit в домене, проверка
  HBAC в IPA, группы через NSS) занимает 1–3 с. repoctlws проверяет пароль один раз
  и затем 300 с использует результат (пользователь, группы, роли) для того же заголовка
  `Authorization`. Пароли не хранятся: ключ кэша — HMAC со случайным ключом процесса.
  Неудачные входы не кэшируются. Смена пароля или ролей вступает в силу не позже чем через
  `cache` секунд.

- **Docker: перевод старого формата.** Записи вида `pool/<name>/<tag>/image.tar`
  (ранние версии) при каждом старте разбираются целиком, а их слои хранятся дважды.
  Переведите их в хранилище слоёв (манифесты и дайджесты для клиентов не меняются):

  ```sh
  T=/usr/share/repoctl/tools/docker-legacy-convert
  sudo install -d -o repoctl -g repoctl /var/lib/repoctl/legacy-quarantine
  sudo -u repoctl $T /var/lib/repoctl/repos/<repo> /var/lib/repoctl/legacy-quarantine          # проверка
  sudo -u repoctl $T /var/lib/repoctl/repos/<repo> /var/lib/repoctl/legacy-quarantine --apply  # перевод
  repoctl load <repo> && repoctl render <repo> --full
  ```

  `image.tar` переносятся в карантин; удалите его после проверки `docker pull`.

Проверка конфигурации:

```sh
sudo -u repoctl repoctld -t -c /etc/repoctl/repoctld.conf
```

### Раскладка каталога репозитория

```text
/var/lib/repoctl/repos/<name>/
  pool/<package>/<version>/<file>             загруженные пакеты (неизменяемые)
  pool/<package>/<version>.disabled/<file>    отключённые версии (nginx их не отдаёт)
  pool/<package>/<alias> -> <version>         алиасы (stable, latest, ...)
  repodata/                                   rpm: repomd.xml, primary/filelists/other
  dists/<dist>/...                            deb: Release, Packages
  os/<arch>/<db>.db, <db>.files               pacman
  v2/...                                      docker registry v2 (blobs — симлинки в blobs/)
  blobs/sha256/<digest>                       docker: слои и конфиги без дубликатов
```

Файлов состояния нет. После перезапуска демон читает отрисованные метаданные и каталог
`pool/`; пакеты заново не разбираются. Метаданные пишутся во временный
`<файл>.rndr-progress` рядом с целевым файлом и атомарно переименовываются (nginx такие
файлы не отдаёт).
Для резервной копии достаточно `/var/lib/repoctl/repos` и `/etc/repoctl`.

---

## 5. Настройка repoctlws (REST и бэкенд UI)

Файл `/etc/repoctl/repoctlws.conf`:

```nginx
server {
    listen    127.0.0.1:8080;                    # только loopback, TLS делает nginx
    repoctld  /run/repoctl/repoctld.sock;
    max_body  4g;                                # не меньше daemon.max_upload
    repo_url  "https://{name}.repo.srv.int/";    # адрес репозитория в UI и командах подключения
}

auth {
    realm       "repoctl";
    basic       on;
    pam_service repoctlws;                       # системные пользователи и SSSD; "off" — отключить
    cache       300;                             # кэш успешных входов, с; 0 — отключить
}

users {                                          # сервисные учётки (CI)
    user ci {
        password "$6$...";                       # openssl passwd -6
        roles    maintainer;
    }
}

roles {
    group   repo-admins       admin;             # системные группы, группы SSSD/LDAP или из токена
    group   repo-maintainers  maintainer;
    default reader;                              # остальные вошедшие; "none" — запретить
}

acl {                                            # первое совпавшее правило решает
    deny  role:maintainer  upload,delete,disable  prod-*;
}
```

Роли:

| Роль | Права |
|---|---|
| `reader` | просмотр, поиск, граф, сводка, команды подключения |
| `maintainer` | всё, что у reader, плюс загрузка, алиасы, следующая версия, включение и отключение, перегенерация |
| `admin` | всё, включая удаление версий, создание и удаление репозиториев, перечитывание конфигурации |

Хэш пароля сервисной учётки:

```sh
openssl passwd -6           # или: mkpasswd -m yescrypt
```

### Вход системными пользователями (PAM)

- **SSSD, FreeIPA, AD через sssd:** работает сразу, `/etc/pam.d/repoctlws` подключает
  `common-auth`, а через него `pam_sss`. На RHEL замените `common-auth`/`common-account`
  на `password-auth`.
- **Локальные пользователи из `/etc/shadow`:** `pam_unix` без root проверяет только
  пароль самого процесса. На Debian/Ubuntu дайте шлюзу группу `shadow`:
  ```sh
  sudo systemctl edit repoctlws     # добавить:
  # [Service]
  # SupplementaryGroups=shadow
  ```
- **Группы для ролей** берутся через NSS (`getgrouplist`), то есть из `/etc/group`, SSSD
  и LDAP одинаково.

### OAuth 2.0 (JWT) и Kerberos

```nginx
auth {
    oauth {
        issuer        https://sso.srv.int/realms/main;
        audience      repoctl;
        public_key    /etc/repoctl/idp-public.pem;    # RS256/PS256/ES256; для HS256 — secret "..."
        user_claim    preferred_username;
        groups_claim  groups;
    }
    kerberos {
        keytab       /etc/repoctl/http.keytab;        # HTTP/repo.srv.int@REALM
        service      HTTP@repo.srv.int;
        strip_realm  on;
    }
}
```

Права на keytab: `sudo chown root:repoctlws /etc/repoctl/http.keytab && sudo chmod 0640 /etc/repoctl/http.keytab`.
Вход в UI поддерживает логин с паролем и вставку Bearer-токена. Kerberos предназначен
для REST-клиентов (`curl --negotiate -u :`).

Проверка конфигурации:

```sh
sudo -u repoctlws repoctlws -t -c /etc/repoctl/repoctlws.conf
```

---

## 6. Настройка nginx

```sh
sudo install -d -m 0750 /etc/ssl/repoctl
sudo install -m 0644 repo.srv.int.crt /etc/ssl/repoctl/   # SAN: repo.srv.int, *.repo.srv.int
sudo install -m 0640 repo.srv.int.key /etc/ssl/repoctl/
sudo chgrp www-data /etc/ssl/repoctl /etc/ssl/repoctl/repo.srv.int.key   # RHEL: nginx

sudo cp /usr/share/doc/repoctl/repoctl.conf /etc/nginx/conf.d/repoctl.conf
sudo sed -i 's/repo\\\.srv\\\.int/repo\\.example\\.org/g; s/repo\.srv\.int/repo.example.org/g' \
    /etc/nginx/conf.d/repoctl.conf          # только если ваш домен не repo.srv.int
sudo nginx -t && sudo systemctl reload nginx
```

Шаблон содержит три `server`:

1. `repo.srv.int`: UI из `/usr/share/repoctl/ui`, `/api/` → `127.0.0.1:8080` с потоковой
   загрузкой без буферизации и лимитом 4 ГБ.
2. `~^(?<repo>…)\.repo\.srv\.int$`: корень `/var/lib/repoctl/repos/$repo`, только GET/HEAD,
   скрытые файлы и `*.disabled` запрещены, индексы не кэшируются. Здесь же правила
   docker registry v2: Content-Type манифестов и заголовок `Docker-Content-Digest`.
3. Редирект с HTTP на HTTPS.

**SELinux (RHEL):**

```sh
sudo semanage fcontext -a -t httpd_sys_content_t "/var/lib/repoctl/repos(/.*)?"
sudo semanage fcontext -a -t httpd_sys_content_t "/usr/share/repoctl/ui(/.*)?"
sudo restorecon -R /var/lib/repoctl/repos /usr/share/repoctl/ui
sudo setsebool -P httpd_can_network_connect 1      # proxy_pass на 127.0.0.1:8080
```

**Внутренний УЦ.** Если сертификат выпущен своим УЦ, положите его в
`/etc/ssl/repoctl/ca.crt`, и шаблон опубликует его как `https://repo.srv.int/ca.crt`.
В UI на вкладке «Подключение» укажите этот адрес и SHA-256
(`sha256sum /etc/ssl/repoctl/ca.crt`): сгенерированная команда проверит отпечаток
перед установкой CA на клиенте.

---

## 7. Запуск

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now repoctld repoctlws
systemctl status repoctld repoctlws
journalctl -u repoctld -f
```

Перечитать конфигурацию без перезапуска (применяются новые репозитории и атрибуты):

```sh
sudo systemctl reload repoctld        # = SIGHUP = repoctl reload = кнопка в UI
```

---

## 8. Проверка

```sh
repoctl ping                                              # pong (пользователь из группы repoctl)
curl -fsS https://repo.srv.int/ | grep -q 'id="root"' && echo UI ok
curl -s -o /dev/null -w '%{http_code}\n' https://repo.srv.int/api/v1/repos     # 401: нужна авторизация
curl -fsS -u ci:<пароль> https://repo.srv.int/api/v1/repos
curl -fsS https://el9.repo.srv.int/repodata/repomd.xml | head -3
curl -fsS https://bookworm.repo.srv.int/dists/bookworm/Release | head -5
curl -fsS https://images.repo.srv.int/v2/                 # {}
```

---

## 9. Первые шаги

1. Откройте `https://repo.srv.int/` и войдите.
2. **Репозитории → «+ Репозиторий»** (нужна роль admin): имя, формат, атрибуты из пресета
   модуля. Конфигурация запишется в `repos.d/` и применится сразу.
3. **Вкладка «Загрузка»:** перетащите пакеты. Для docker загружается архив
   `docker save -o app.tar app:1.0`.
4. **Вкладка «Подключение»:** готовая bash-команда для клиента. Например, для `el9`:

   ```bash
   sudo tee /etc/yum.repos.d/el9.repo >/dev/null <<'EOF'
   [el9]
   name=el9 (repoctl)
   baseurl=https://el9.repo.srv.int/
   enabled=1
   gpgcheck=0
   repo_gpgcheck=0
   metadata_expire=5m
   EOF
   if command -v dnf >/dev/null 2>&1; then sudo dnf makecache --repo=el9; else sudo yum makecache; fi
   ```

   Команды генерируются под формат репозитория:
   - rpm: `/etc/yum.repos.d/<name>.repo`;
   - deb: deb822 `.sources` или строка `.list` с `distribution` и `component` из атрибутов;
   - pacman: секция в `/etc/pacman.conf`, добавляется один раз;
   - docker: `docker pull <name>.repo.srv.int/<image>:<tag>`.

   При необходимости к команде добавляется установка CA с проверкой отпечатка.

Те же операции из консоли:

```sh
repoctl repo-create el10 rpm
repoctl upload el9 ./tool-1.2-1.el9.x86_64.rpm
repoctl list el9                      # пакеты: одна строка на имя (--pattern, --offset, --limit)
repoctl list el9 tool                 # версии пакета tool
repoctl status                        # состояние демона, очередь задач
repoctl jobs el9                      # текущие и недавние задачи репозитория
repoctl alias el9 tool stable 1.2-1
repoctl disable el9 tool 1.1-1
```

---

## 10. CI/CD

```sh
# следующая версия пакета (auto | release | patch | minor | major)
curl -fsS -u ci:$PASS "https://repo.srv.int/api/v1/repos/el9/packages/tool/next-version?part=patch"

# загрузка (поток, без буферизации в nginx); ?force=1 — заменить файл той же версии
curl -fsS -u ci:$PASS -T tool-1.2-2.el9.x86_64.rpm https://repo.srv.int/api/v1/repos/el9/packages/

# не ждать регистрации: 202 + номер задачи, затем ожидание её завершения
curl -fsS -u ci:$PASS -T tool-1.2-2.el9.x86_64.rpm \
  "https://repo.srv.int/api/v1/repos/el9/packages/tool-1.2-2.el9.x86_64.rpm?async=1"
curl -fsS -u ci:$PASS "https://repo.srv.int/api/v1/jobs/<id>?wait=1"

# пометить версию как stable
curl -fsS -u ci:$PASS -X PUT \
  "https://repo.srv.int/api/v1/repos/el9/packages/tool/aliases/stable?version=1.2-2"

# собрать пакет из каталога без rpmbuild/dpkg-deb и загрузить
repoctl -c /etc/repoctl/repoctld.conf build deb ./stage -o app_1.0-1_amd64.deb \
    --name app --version 1.0-1 --arch amd64 --summary "My app" --requires "libc6"
```

Полный список эндпоинтов — в `AGENTS.md`, раздел 3.6.

---

## 11. Обновление repoctl

```sh
tar xzf repoctl-<новая версия>.tar.gz && cd repoctl-<новая версия>
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
      -DCMAKE_INSTALL_SYSCONFDIR=/etc -DREPOCTL_MODULE_DIR=/usr/lib/repoctl
cmake --build build -j"$(nproc)"
sudo cmake --install build && sudo ldconfig
sudo systemctl restart repoctld repoctlws
```

Данные в `/var/lib/repoctl/repos` и конфиги в `/etc/repoctl` установка не трогает.
`cmake --install` перезаписывает примеры конфигов, поэтому перед обновлением сохраните
свои `repoctld.conf` и `repoctlws.conf` (или держите их в системе управления конфигурацией).
Во время перезапуска раздача пакетов через nginx не прерывается.

---

## 12. Безопасность и ограничения

- **Метаданные не подписаны.** Клиентам нужны `gpgcheck=0`, `Trusted: yes` или
  `SigLevel = Optional TrustAll`, и генератор команд так и делает. Используйте только
  во внутренней сети с TLS.
- **Изменения только через `repoctld`.** Его сокет доступен группе `repoctl`; nginx и
  клиенты работают только на чтение.
- **`repoctlws` слушает только loopback.** Наружу его выставляет nginx с TLS.
- **Docker-реестр только для чтения.** `docker push` не поддерживается, образы
  загружаются через UI, REST или `repoctl upload`.
- **Kerberos и PAM/SSSD** собраны и проверены на отказ при неверных данных, но не
  проверялись с живыми KDC и SSSD. Проверьте вход на своей инфраструктуре до ввода
  в эксплуатацию.

---

## 13. Диагностика

| Симптом | Причина / решение |
|---|---|
| UI: «repoctld недоступен» | `systemctl status repoctld`; права группы `repoctl` на `/run/repoctl/repoctld.sock` у `repoctlws` |
| 401 при верном пароле системного пользователя | PAM: SSSD или `SupplementaryGroups=shadow` (раздел 5); `journalctl -u repoctlws` |
| 403 в UI | роль или ACL: «Демон» → «Текущий пользователь» показывает роли и группы |
| 404 на `https://<name>.repo.srv.int/` | имя не совпадает с каталогом `/var/lib/repoctl/repos/<name>` или в `repository` задан нестандартный `path` |
| 413 при загрузке | `client_max_body_size` (nginx), `max_body` (repoctlws), `max_upload` (repoctld) |
| Пакет «висит» или метаданные не обновились | `repoctl status`, `repoctl jobs <repo>`: очередь, ошибки задач (код и сообщение) |
| Пакет загружен, но его нет в индексе | файл не распознан модулем: `repoctl inspect <файл>`; в UI он отмечен «не распознан» |
| dnf: конфликт с `filesystem` для пакета из `repoctl build` | соберите с `--own-dirs auto` (по умолчанию), не используйте `all` |
| SELinux: 403/502 в nginx | раздел 6, `semanage fcontext` и `httpd_can_network_connect` |

---

## 14. Удаление

```sh
sudo systemctl disable --now repoctlws repoctld
sudo rm -f /etc/nginx/conf.d/repoctl.conf && sudo systemctl reload nginx
xargs -a build/install_manifest.txt sudo rm -f
sudo rm -rf /etc/repoctl /var/lib/repoctl       # данные репозиториев: только если они больше не нужны
sudo userdel repoctlws; sudo userdel repoctl
```
