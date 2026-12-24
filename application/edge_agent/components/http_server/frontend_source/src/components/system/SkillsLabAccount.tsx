import { createEffect, createSignal, onCleanup, Show, type Component } from 'solid-js';
import {
  fetchSkillsLabAccount,
  logoutSkillsLab,
  type SkillsLabAccountInfo,
} from '../../api/client';
import { t, tf } from '../../i18n';
import { componentAvailable } from '../../state/config';
import { pushToast } from '../../state/toast';
import { Button } from '../ui/Button';

const LOGOUT_POLL_MS = 1000;
// The package worker may finish a running download before it handles the sign-out.
const LOGOUT_POLLS = 30;

export const SkillsLabAccount: Component = () => {
  const [account, setAccount] = createSignal<SkillsLabAccountInfo | null>(null);
  const [busy, setBusy] = createSignal(false);
  let timer: ReturnType<typeof setTimeout> | undefined;
  let disposed = false;
  onCleanup(() => {
    disposed = true;
    clearTimeout(timer);
  });

  const delay = (ms: number) => new Promise<void>((resolve) => (timer = setTimeout(resolve, ms)));
  const load = async () => {
    try {
      const next = await fetchSkillsLabAccount();
      if (!disposed) setAccount(next);
    } catch {
      if (!disposed) setAccount(null);
    }
  };

  createEffect(
    () => componentAvailable('skills_lab'),
    (available) => {
      if (available) void load();
    },
  );

  const logout = async () => {
    if (!window.confirm(t('skillsLabLogoutConfirm') as string)) return;
    setBusy(true);
    try {
      await logoutSkillsLab();
      for (let i = 0; i < LOGOUT_POLLS && !disposed; i++) {
        await delay(LOGOUT_POLL_MS);
        await load();
        if (!account()?.signed_in) {
          pushToast(t('skillsLabSignedOut') as string, 'success');
          return;
        }
      }
    } catch {
      pushToast(t('skillsLabLogoutFailed') as string, 'error');
    } finally {
      if (!disposed) setBusy(false);
    }
  };

  const status = () => {
    const info = account();
    if (!componentAvailable('skills_lab') || !info?.available)
      return t('configNotCompiled') as string;
    if (info.signed_in) return tf('skillsLabSignedInAs', { account: info.account || '-' });
    return t(info.pending ? 'skillsLabPending' : 'skillsLabSignedOutHint') as string;
  };

  return (
    <div class="flex items-center justify-between gap-3">
      <span class="flex min-w-0 flex-col">
        <span class="text-[0.82rem] text-[var(--color-text-primary)]">{t('skillsLabAccount')}</span>
        <span class="text-[0.7rem] text-[var(--color-text-muted)]">{status()}</span>
      </span>
      <Show when={account()?.signed_in}>
        <Button variant="secondary" size="sm" disabled={busy()} onClick={() => void logout()}>
          {busy() ? t('skillsLabSigningOut') : t('skillsLabLogout')}
        </Button>
      </Show>
    </div>
  );
};
