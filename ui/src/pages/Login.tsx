import { useState } from "react";
import type { FormEvent } from "react";
import type { Credentials } from "../api";

export default function Login(props: { onLogin: (c: Credentials) => Promise<void>; error?: string }) {
  const [mode, setMode] = useState<"basic" | "bearer">("basic");
  const [user, setUser] = useState("");
  const [secret, setSecret] = useState("");
  const [busy, setBusy] = useState(false);

  const submit = async (e: FormEvent) => {
    e.preventDefault();
    setBusy(true);
    await props.onLogin(mode === "basic" ? { kind: "basic", user, secret } : { kind: "bearer", secret: secret.trim() });
    setBusy(false);
  };

  return (
    <div className="center">
      <form className="card login" onSubmit={submit}>
        <h1>
          <img src="/favicon.svg" alt="" width={28} height={28} /> repoctl
        </h1>
        <p className="muted">Управление репозиториями repoctld</p>
        <div className="segmented">
          <button type="button" className={mode === "basic" ? "active" : ""} onClick={() => setMode("basic")}>
            Логин и пароль
          </button>
          <button type="button" className={mode === "bearer" ? "active" : ""} onClick={() => setMode("bearer")}>
            Токен OAuth
          </button>
        </div>
        {mode === "basic" ? (
          <>
            <label>
              Пользователь
              <input autoFocus autoComplete="username" value={user} onChange={(e) => setUser(e.target.value)} required />
            </label>
            <label>
              Пароль
              <input
                type="password"
                autoComplete="current-password"
                value={secret}
                onChange={(e) => setSecret(e.target.value)}
                required
              />
            </label>
            <p className="hint">Пользователи из repoctlws.conf или системные (PAM / SSSD).</p>
          </>
        ) : (
          <label>
            Bearer-токен (JWT)
            <textarea rows={5} value={secret} onChange={(e) => setSecret(e.target.value)} required />
          </label>
        )}
        {props.error && <div className="error-box">{props.error}</div>}
        <button className="btn btn-primary btn-wide" disabled={busy}>
          {busy ? "Вход…" : "Войти"}
        </button>
        <p className="hint">Учётные данные хранятся только в этой вкладке (sessionStorage).</p>
      </form>
    </div>
  );
}
