import { useCallback, useEffect, useState } from "react";
import { Api, loadCredentials, saveCredentials } from "./api";
import type { Credentials, Whoami } from "./api";
import { AppProvider, errorText } from "./app";
import { Spinner } from "./components";
import Layout from "./Layout";
import Login from "./pages/Login";

interface Session {
  creds: Credentials;
  who: Whoami;
  repoUrl: string | null;
}

async function open(creds: Credentials): Promise<Session> {
  const api = new Api(creds, () => undefined);
  const who = await api.whoami();
  let repoUrl: string | null = null;
  try {
    repoUrl = (await api.config()).repo_url;
  } catch {
    /* older gateway without /config: fall back to <name>.<ui host> */
  }
  return { creds, who, repoUrl };
}

export default function Root() {
  const [session, setSession] = useState<Session | null>(null);
  const [booting, setBooting] = useState(true);
  const [loginError, setLoginError] = useState<string>();

  useEffect(() => {
    const saved = loadCredentials();
    if (!saved) {
      setBooting(false);
      return;
    }
    open(saved)
      .then(setSession)
      .catch(() => saveCredentials(null))
      .finally(() => setBooting(false));
  }, []);

  const logout = useCallback(() => {
    saveCredentials(null);
    setSession(null);
  }, []);

  const login = async (creds: Credentials) => {
    setLoginError(undefined);
    try {
      const s = await open(creds);
      saveCredentials(creds);
      setSession(s);
    } catch (e) {
      setLoginError(errorText(e));
    }
  };

  if (booting) {
    return (
      <div className="center">
        <Spinner />
      </div>
    );
  }
  if (!session) return <Login onLogin={login} error={loginError} />;
  return (
    <AppProvider creds={session.creds} who={session.who} repoUrlTemplate={session.repoUrl} onLogout={logout}>
      <Layout />
    </AppProvider>
  );
}
