import type { JSX } from '@solidjs/web';
import { componentAvailable } from '../state/config';
import { ConfigApplyStatus } from '../components/ui/ConfigApplyStatus';
import {
  createEffect,
  createSignal,
  onCleanup,
  Show,
  type Component,
  type Setter,
  type StoreSetter,
} from 'solid-js';
import { generate } from 'lean-qr';
import { t } from '../i18n';
import type { AppConfig, WechatLoginStatus } from '../api/client';
import { cancelWechatLogin, pollWechatLoginStatus, startWechatLogin } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { TextInput, SelectInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Button } from '../components/ui/Button';
import { Banner } from '../components/ui/Banner';
import { Switch } from '../components/ui/Switch';
import { WECHAT_DEFAULT_BASE_URL, WECHAT_DEFAULT_CDN_BASE_URL } from '../constants/wechat';
import { pushToast } from '../state/toast';

type ImForm = {
  telegram_enabled: string;
  qq_enabled: string;
  feishu_enabled: string;
  wechat_enabled: string;
  wechat_token: string;
  wechat_base_url: string;
  wechat_cdn_base_url: string;
  wechat_account_id: string;
  qq_app_id: string;
  qq_app_secret: string;
  qq_msg_type: string;
  feishu_app_id: string;
  feishu_app_secret: string;
  tg_bot_token: string;
};

/* ── Shared styles ──────────────────────────────────────────────────── */

const ROW_CLASS =
  'flex items-center gap-3 py-3 page-inset hover:bg-white/[0.015] transition-colors select-none';

/* ── Platform row ───────────────────────────────────────────────────── */

type PlatformRowProps = {
  label: string;
  configured: boolean;
  open: boolean;
  onToggle: () => void;
  onDelete: () => void;
  children: JSX.Element;
};

const ChevronIcon: Component<{ open: boolean }> = (props) => (
  <svg
    class={[
      'w-3.5 h-3.5 transition-transform duration-150 shrink-0',
      props.open ? 'rotate-90' : '',
    ].join(' ')}
    viewBox="0 0 24 24"
    fill="none"
    stroke="currentColor"
    stroke-width="2.5"
    stroke-linecap="round"
    stroke-linejoin="round"
    aria-hidden="true"
  >
    <path d="M9 6l6 6-6 6" />
  </svg>
);

const PlatformRow: Component<PlatformRowProps> = (props) => (
  <div>
    {/* Header row — always clickable */}
    <div
      class={[ROW_CLASS, 'cursor-pointer'].join(' ')}
      onClick={props.onToggle}
      role="button"
      aria-expanded={props.open ? 'true' : 'false'}
      tabindex={0}
      onKeyDown={(e) => {
        if (e.key === 'Enter' || e.key === ' ') {
          e.preventDefault();
          props.onToggle();
        }
      }}
    >
      <span class="flex-1 flex items-center gap-2 min-w-0">
        <span class="text-[0.9rem] font-semibold text-[var(--color-text-primary)] truncate">
          {props.label}
        </span>
        <Show
          when={props.configured}
          fallback={
            <span class="text-[0.75rem] text-[var(--color-text-muted)] italic">
              {t('imNotConfigured')}
            </span>
          }
        >
          <span class="inline-flex items-center gap-1 text-[0.74rem] font-medium text-emerald-400 bg-emerald-500/10 px-1.5 py-0.5 rounded-full">
            <span class="w-1.5 h-1.5 rounded-full bg-emerald-400 inline-block" />
          </span>
        </Show>
      </span>

      {/* Right-side: delete (configured) or just chevron */}
      <div class="flex items-center gap-2 text-[var(--color-text-muted)]">
        <Show when={props.configured}>
          <Button
            size="xs"
            variant="ghost"
            onClick={(e) => {
              e.stopPropagation();
              props.onDelete();
            }}
          >
            {t('imClearConf')}
          </Button>
        </Show>
        <ChevronIcon open={props.open} />
      </div>
    </div>

    <Show when={props.open}>
      <div class="page-inset pb-5 pt-1 bg-white/[0.015] border-t border-[var(--color-border-subtle)]">
        {props.children}
      </div>
    </Show>
  </div>
);

/* ── WeChat config panel ────────────────────────────────────────────── */

type WechatConfigProps = {
  form: ImForm;
  setForm: StoreSetter<ImForm>;
  onLoginComplete: (data: WechatLoginStatus) => void;
};

const WechatConfig: Component<WechatConfigProps> = (props) => {
  const [showAdvanced, setShowAdvanced] = createSignal(false);

  const handleLoginComplete = (data: WechatLoginStatus) => {
    /* Expand advanced so user can see filled fields */
    setShowAdvanced(true);
    props.onLoginComplete(data);
  };

  return (
    <div class="flex flex-col gap-3 pt-2">
      <WechatQrPanel onComplete={handleLoginComplete} />

      {/* Advanced settings toggle */}
      <button
        type="button"
        class="flex items-center gap-1.5 text-[0.82rem] text-[var(--color-text-muted)] hover:text-[var(--color-text-primary)] transition-colors w-fit"
        onClick={() => setShowAdvanced((v) => !v)}
        aria-expanded={showAdvanced() ? 'true' : 'false'}
      >
        <ChevronIcon open={showAdvanced()} />
        <span>{t('imAdvancedSettings')}</span>
      </button>

      <Show when={showAdvanced()}>
        <div class="grid gap-3 sm:grid-cols-2 pt-1">
          <TextInput
            type="password"
            label={t('wechatToken')}
            value={props.form.wechat_token}
            onInput={(e) => props.setForm((draft) => { draft.wechat_token = e.currentTarget.value; })}
          />
          <TextInput
            label={t('wechatAccountId')}
            placeholder={t('wechatAccountIdPlaceholder') as string}
            value={props.form.wechat_account_id}
            onInput={(e) => props.setForm((draft) => { draft.wechat_account_id = e.currentTarget.value; })}
          />
          <TextInput
            label={t('wechatBaseUrl')}
            placeholder={t('wechatBaseUrlPlaceholder') as string}
            value={props.form.wechat_base_url}
            readonly
          />
          <TextInput
            label={t('wechatCdnBaseUrl')}
            placeholder={t('wechatCdnBaseUrlPlaceholder') as string}
            value={props.form.wechat_cdn_base_url}
            readonly
          />
        </div>
      </Show>
    </div>
  );
};

/* ── WeChat QR login panel ──────────────────────────────────────────── */

const WechatQrPanel: Component<{ onComplete: (data: WechatLoginStatus) => void }> = (props) => {
  const [status, setStatus] = createSignal<WechatLoginStatus | null>(null);
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  let canvasRef: HTMLCanvasElement | undefined;
  let pollTimer: ReturnType<typeof setTimeout> | null = null;

  const stopPolling = () => {
    if (pollTimer) {
      clearTimeout(pollTimer);
      pollTimer = null;
    }
  };

  const renderQr = (data?: string) => {
    if (!canvasRef) return;
    if (!data) {
      canvasRef.getContext('2d')?.clearRect(0, 0, canvasRef.width, canvasRef.height);
      return;
    }
    try {
      generate(data).toCanvas(canvasRef);
    } catch {
      /* ignore render errors */
    }
  };

  const applyStatus = (data: WechatLoginStatus) => {
    setStatus(data);
    setError(null);
    renderQr(data.qr_data_url);
    if (data.completed && data.token) {
      stopPolling();
      props.onComplete(data);
    }
  };

  const poll = async () => {
    try {
      const data = await pollWechatLoginStatus();
      applyStatus(data);
      if (data.active && !data.completed) {
        pollTimer = setTimeout(poll, 1500);
      }
    } catch (err) {
      setError((err as Error).message);
      stopPolling();
    }
  };

  /* Poll once on mount to restore any in-progress session. */
  poll();

  onCleanup(stopPolling);

  const startLogin = async () => {
    setBusy(true);
    setError(null);
    stopPolling();
    try {
      const data = await startWechatLogin('', true);
      applyStatus(data);
      pollTimer = setTimeout(poll, 1000);
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  };

  const cancelLogin = async () => {
    setBusy(true);
    setError(null);
    stopPolling();
    try {
      await cancelWechatLogin();
      setStatus({ status: 'cancelled', message: t('wechatLoginCancelledMsg') as string });
      renderQr('');
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  };

  const statusText = () => {
    const s = status()?.status;
    return s ? (t('wechatLoginStatusPrefix') as string) + s : (t('wechatLoginStatus') as string);
  };

  return (
    <div class="flex flex-col gap-3">
      {/* Controls */}
      <div class="flex items-center justify-between gap-3 flex-wrap">
        <p class="text-[0.82rem] text-[var(--color-text-muted)] m-0">{statusText()}</p>
        <div class="flex gap-2">
          <Button size="sm" variant="secondary" onClick={startLogin} disabled={busy()}>
            {t('wechatLoginGenerate')}
          </Button>
          <Button
            size="sm"
            variant="secondary"
            onClick={cancelLogin}
            disabled={busy() || !status()?.active}
          >
            {t('wechatLoginCancel')}
          </Button>
        </div>
      </div>

      <Banner kind="error" message={error() ?? undefined} />
      <Banner kind="info" message={status()?.message ?? undefined} />

      <Show when={status()?.qr_data_url}>
        <div class="flex flex-col items-center gap-2 py-2">
          <canvas
            ref={canvasRef}
            class="block w-full max-w-[200px] rounded-xl bg-white p-2.5"
            style={{ 'image-rendering': 'pixelated' }}
          />
          <a
            href={status()!.qr_data_url!}
            target="_blank"
            rel="noopener noreferrer"
            class="text-[0.82rem] text-[var(--color-accent-soft)] hover:underline"
          >
            {t('wechatLoginOpenLink')}
          </a>
        </div>
      </Show>

      <p class="text-[0.76rem] text-[var(--color-text-muted)] leading-relaxed m-0">
        {t('wechatLoginNote')}
      </p>
    </div>
  );
};

/* ── Main page ──────────────────────────────────────────────────────── */

export const ImPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<ImForm>({
    tab: 'im',
    groups: ['im'],
    toForm: (config: Partial<AppConfig>) => ({
      telegram_enabled: config.telegram_enabled ?? 'true',
      qq_enabled: config.qq_enabled ?? 'true',
      feishu_enabled: config.feishu_enabled ?? 'true',
      wechat_enabled: config.wechat_enabled ?? 'true',
      wechat_token: config.wechat_token ?? '',
      wechat_base_url: config.wechat_base_url ?? '',
      wechat_cdn_base_url: config.wechat_cdn_base_url ?? '',
      wechat_account_id: config.wechat_account_id ?? '',
      qq_app_id: config.qq_app_id ?? '',
      qq_app_secret: config.qq_app_secret ?? '',
      qq_msg_type: config.qq_msg_type ?? '0',
      feishu_app_id: config.feishu_app_id ?? '',
      feishu_app_secret: config.feishu_app_secret ?? '',
      tg_bot_token: config.tg_bot_token ?? '',
    }),
    fromForm: (form) => ({
      telegram_enabled: form.telegram_enabled,
      qq_enabled: form.qq_enabled,
      feishu_enabled: form.feishu_enabled,
      wechat_enabled: form.wechat_enabled,
      wechat_token: form.wechat_token,
      wechat_base_url: form.wechat_base_url.trim(),
      wechat_cdn_base_url: form.wechat_cdn_base_url.trim(),
      wechat_account_id: form.wechat_account_id.trim(),
      qq_app_id: form.qq_app_id.trim(),
      qq_app_secret: form.qq_app_secret,
      qq_msg_type: form.qq_msg_type,
      feishu_app_id: form.feishu_app_id.trim(),
      feishu_app_secret: form.feishu_app_secret,
      tg_bot_token: form.tg_bot_token.trim(),
    }),
  });
  type Channel = 'telegram' | 'qq' | 'feishu' | 'wechat';
  const channelEnabled = (channel: Channel) => tab.form[`${channel}_enabled`] === 'true';
  const toggleChannel = (channel: Channel, enabled: boolean) =>
    tab.setForm((draft) => { draft[`${channel}_enabled`] = enabled ? 'true' : 'false'; });

  // Fill after loading so repaired URLs remain part of the save patch.
  createEffect(
    () => ({
      ready: !tab.loading() && !tab.error(),
      baseEmpty: !tab.form.wechat_base_url.trim(),
      cdnEmpty: !tab.form.wechat_cdn_base_url.trim(),
    }),
    ({ ready, baseEmpty, cdnEmpty }) => {
      if (!ready || (!baseEmpty && !cdnEmpty)) return;
      tab.setForm((draft) => {
        if (baseEmpty) draft.wechat_base_url = WECHAT_DEFAULT_BASE_URL;
        if (cdnEmpty) draft.wechat_cdn_base_url = WECHAT_DEFAULT_CDN_BASE_URL;
      });
    },
  );

  /* Per-platform open state */
  const [openSet, setOpenSet] = createSignal(new Set<string>());
  const isOpen = (id: string) => openSet().has(id);
  const toggle = (id: string) =>
    setOpenSet((prev) => {
      const next = new Set(prev);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      return next;
    });
  const close = (id: string) =>
    setOpenSet((prev) => {
      const next = new Set(prev);
      next.delete(id);
      return next;
    });

  /* Derived "configured" states */
  const isWechatConfigured = () => !!tab.form.wechat_token.trim();
  const isQqConfigured = () => !!tab.form.qq_app_id.trim() && !!tab.form.qq_app_secret;
  const isFeishuConfigured = () => !!tab.form.feishu_app_id.trim() && !!tab.form.feishu_app_secret;
  const isTelegramConfigured = () => !!tab.form.tg_bot_token.trim();

  const clearPlatform = (
    id: string,
    fields: (keyof ImForm)[],
    setFn: (key: keyof ImForm, val: string) => void,
  ) => {
    fields.forEach((f) => setFn(f, ''));
    close(id);
  };

  const setField = (key: keyof ImForm, value: string) => tab.setForm((draft) => { draft[key] = value; });

  /* WeChat QR login completed → populate form fields, panel is already open */
  const onWechatLoginComplete = (data: WechatLoginStatus) => {
    tab.setForm((draft) => {
      if (data.token) draft.wechat_token = data.token;
      draft.wechat_base_url = data.base_url?.trim() || WECHAT_DEFAULT_BASE_URL;
      if (!draft.wechat_cdn_base_url.trim()) draft.wechat_cdn_base_url = WECHAT_DEFAULT_CDN_BASE_URL;
      if (data.account_id) draft.wechat_account_id = data.account_id;
    });
    pushToast(t('imWechatCredsFilled') as string, 'info', 6000);
  };

  return (
    <TabShell>
      <PageHeader title={t('navIm') as string} description={t('sectionIm') as string} />

      <Show when={tab.error()}>
        <div class="page-inset pt-4">
          <Banner kind="error" message={tab.error() ?? undefined} />
        </div>
      </Show>

      {/* Platform list — flat rows with dividers, no card borders */}
      <div class="divide-y divide-[var(--color-border-subtle)] mt-2">
        {/* WeChat */}
        <Show when={componentAvailable('im.wechat')}>
          <PlatformRow
            label={t('imWechatTitle') as string}
            configured={isWechatConfigured()}
            open={isOpen('wechat')}
            onToggle={() => toggle('wechat')}
            onDelete={() => {
              clearPlatform('wechat', ['wechat_token', 'wechat_account_id'], setField);
              tab.setForm((draft) => {
                draft.wechat_base_url = WECHAT_DEFAULT_BASE_URL;
                draft.wechat_cdn_base_url = WECHAT_DEFAULT_CDN_BASE_URL;
              });
            }}
          >
            <div class="pb-4">
              <Switch
                label={t('channelEnabled') as string}
                checked={channelEnabled('wechat')}
                onChange={(value) => toggleChannel('wechat', value)}
              />
            </div>
            <WechatConfig
              form={tab.form}
              setForm={tab.setForm}
              onLoginComplete={onWechatLoginComplete}
            />
          </PlatformRow>
        </Show>

        {/* QQ */}
        <Show when={componentAvailable('im.qq')}>
          <PlatformRow
            label={t('imQqTitle') as string}
            configured={isQqConfigured()}
            open={isOpen('qq')}
            onToggle={() => toggle('qq')}
            onDelete={() => clearPlatform('qq', ['qq_app_id', 'qq_app_secret'], setField)}
          >
            <div class="pb-4">
              <Switch
                label={t('channelEnabled') as string}
                checked={channelEnabled('qq')}
                onChange={(value) => toggleChannel('qq', value)}
              />
            </div>
            <div class="grid gap-3 sm:grid-cols-2 pt-2">
              <TextInput
                label={t('qqAppId')}
                value={tab.form.qq_app_id}
                onInput={(e) => tab.setForm((draft) => { draft.qq_app_id = e.currentTarget.value; })}
              />
              <TextInput
                type="password"
                label={t('qqAppSecret')}
                value={tab.form.qq_app_secret}
                onInput={(e) => tab.setForm((draft) => { draft.qq_app_secret = e.currentTarget.value; })}
              />
              <SelectInput
                label={t('qqMsgType')}
                value={tab.form.qq_msg_type}
                onChange={(e) => tab.setForm((draft) => { draft.qq_msg_type = e.currentTarget.value; })}
              >
                <option value="0">{t('qqMsgTypePlain')}</option>
                <option value="2">{t('qqMsgTypeMarkdown')}</option>
              </SelectInput>
            </div>
          </PlatformRow>
        </Show>

        {/* Feishu */}
        <Show when={componentAvailable('im.feishu')}>
          <PlatformRow
            label={t('imFeishuTitle') as string}
            configured={isFeishuConfigured()}
            open={isOpen('feishu')}
            onToggle={() => toggle('feishu')}
            onDelete={() =>
              clearPlatform('feishu', ['feishu_app_id', 'feishu_app_secret'], setField)
            }
          >
            <div class="pb-4">
              <Switch
                label={t('channelEnabled') as string}
                checked={channelEnabled('feishu')}
                onChange={(value) => toggleChannel('feishu', value)}
              />
            </div>
            <div class="grid gap-3 sm:grid-cols-2 pt-2">
              <TextInput
                label={t('feishuAppId')}
                value={tab.form.feishu_app_id}
                onInput={(e) => tab.setForm((draft) => { draft.feishu_app_id = e.currentTarget.value; })}
              />
              <TextInput
                type="password"
                label={t('feishuAppSecret')}
                value={tab.form.feishu_app_secret}
                onInput={(e) => tab.setForm((draft) => { draft.feishu_app_secret = e.currentTarget.value; })}
              />
            </div>
          </PlatformRow>
        </Show>

        {/* Telegram */}
        <Show when={componentAvailable('im.telegram')}>
          <PlatformRow
            label={t('imTelegramTitle') as string}
            configured={isTelegramConfigured()}
            open={isOpen('telegram')}
            onToggle={() => toggle('telegram')}
            onDelete={() => clearPlatform('telegram', ['tg_bot_token'], setField)}
          >
            <div class="pb-4">
              <Switch
                label={t('channelEnabled') as string}
                checked={channelEnabled('telegram')}
                onChange={(value) => toggleChannel('telegram', value)}
              />
            </div>
            <div class="pt-2">
              <TextInput
                full
                type="password"
                label={t('tgBotToken')}
                value={tab.form.tg_bot_token}
                onInput={(e) => tab.setForm((draft) => { draft.tg_bot_token = e.currentTarget.value; })}
              />
            </div>
          </PlatformRow>
        </Show>
      </div>

      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => tab.save().catch(() => undefined)}
        onDiscard={tab.discard}
        note={t('configAutoApply') as string}
      />
      <ConfigApplyStatus groups={['im']} />
      <Show when={tab.error()}>
        <div class="page-inset pb-4">
          <Button variant="secondary" onClick={() => void tab.reload()}>
            {t('configReloadDraft')}
          </Button>
        </div>
      </Show>
    </TabShell>
  );
};
