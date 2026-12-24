import { Button } from '../components/ui/Button';
import { ConfigApplyStatus } from '../components/ui/ConfigApplyStatus';
import { For, Show, type Component } from 'solid-js';
import { currentLocale, LOCALES, t, tf } from '../i18n';
import type { AppConfig } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { appStatus, componentAvailable, appConfigProviders, wifiConnecting } from '../state/config';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock, StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextInput, SelectInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';

type BasicForm = {
  wifi_ssid: string;
  wifi_password: string;
  ap_ssid: string;
  ap_password: string;
  ap_behavior: string;
  time_timezone: string;
  ui_language: string;
};

function wifiErrorMessage(error: string) {
  switch (error) {
    case 'ESP_ERR_WIFI_PASSWORD': return t('wifiAuthFailed');
    case 'ESP_ERR_WIFI_SSID': return t('wifiNotFound');
    case 'ESP_ERR_TIMEOUT': return t('wifiTimeout');
    case 'ESP_FAIL': return t('wifiDisconnected');
    default: return error ? `${t('wifiDisconnected')} (${error})` : t('wifiDisconnected');
  }
}

export const BasicPage: Component = () => {
  const tab = createConfigTab<BasicForm>({
    tab: 'basic',
    groups: ['wifi', 'time', 'system_ui'],
    toForm: (config: Partial<AppConfig>) => ({
      wifi_ssid: config.wifi_ssid ?? '',
      wifi_password: config.wifi_password ?? '',
      ap_ssid: config.ap_ssid ?? '',
      ap_password: config.ap_password ?? '',
      ap_behavior: config.ap_behavior ?? 'keep',
      time_timezone: config.time_timezone ?? '',
      ui_language: config.ui_language ?? 'en',
    }),
    fromForm: (form) => ({
      wifi_ssid: form.wifi_ssid.trim(),
      wifi_password: form.wifi_password,
      ap_ssid: form.ap_ssid.trim(),
      ap_password: form.ap_password,
      ap_behavior: form.ap_behavior,
      time_timezone: form.time_timezone.trim(),
      ui_language: form.ui_language,
    }),
  });
  const connection = () => {
    const status = appStatus();
    if (wifiConnecting()) return { kind: 'info', text: t('wifiConnecting') } as const;
    if (status?.wifi_connected) {
      return { kind: 'success', text: tf('wifiConnected', { ssid: status.sta_ssid ?? '', ip: status.ip }) } as const;
    }
    if (!status?.sta_ssid) return;
    const reason = status.sta_error;
    if (!reason) return { kind: 'info', text: t('wifiConnecting') } as const;
    const detail = wifiErrorMessage(reason);
    return { kind: 'error', text: detail + ' ' + t('wifiRetrying') } as const;
  };
  const lastFailure = () => {
    const provider = appConfigProviders().wifi;
    if (wifiConnecting() || tab.error() || provider?.state !== 'failed') return;
    return tf('wifiChangeFailed', { reason: wifiErrorMessage(provider.error) });
  };
  const currentApSsid = () => appStatus()?.ap_ssid ?? '';

  const apNameHint = () => {
    const ssid = currentApSsid();
    return ssid ? tf('apNameHint', { ssid }) : '';
  };

  const timezoneHint = () =>
    currentLocale() === 'zh-cn' ? (
      <>
        仅接受 POSIX TZ 字符串，符号与日常 UTC 表示相反。北京时间（UTC+8）应写作 "CST-8"
        ，纽约（UTC-5）写作 "EST5"。可在
        <a
          href="https://github.com/nayarsystems/posix_tz_db/blob/master/zones.csv"
          target="_blank"
          rel="noopener noreferrer"
          class="underline underline-offset-2 hover:text-[var(--color-text-primary)]"
        >
          此表格
        </a>
        查阅 IANA 时区与 POSIX 表达转换关系。
      </>
    ) : (
      (t('timezoneHelp') as string)
    );

  return (
    <TabShell>
      <PageHeader title={t('navBasic') as string} description={t('configAutoApply') as string} />
      <Show when={connection()}>
        {(info) => (
          <div class="page-inset pt-4">
            <Banner kind={info().kind} message={info().text} />
          </div>
        )}
      </Show>
      <Show when={lastFailure()}>
        <div class="page-inset pt-4">
          <Banner kind="error" message={lastFailure()} />
        </div>
      </Show>
      <Show when={tab.error()}>
        <div class="page-inset pt-4">
          <Banner kind="error" message={tab.error() ?? undefined} />
        </div>
      </Show>
      <fieldset
        disabled={tab.loading() || tab.saving()}
        class="m-0 min-w-0 border-0 p-0 divide-y divide-[var(--color-border-subtle)] mt-2 disabled:opacity-60"
      >
        <StaticConfigBlock title={t('sectionWifi') as string}>
          <div class="grid gap-3 sm:grid-cols-2 pt-2">
            <TextInput
              label={t('wifiSsid')}
              autocomplete="off"
              value={tab.form.wifi_ssid}
              onInput={(event) => tab.setForm((draft) => { draft.wifi_ssid = event.currentTarget.value; })}
            />
            <TextInput
              type="password"
              label={t('wifiPassword')}
              autocomplete="new-password"
              value={tab.form.wifi_password}
              onInput={(event) => tab.setForm((draft) => { draft.wifi_password = event.currentTarget.value; })}
            />
            <TextInput
              label={t('apName')}
              autocomplete="off"
              hint={apNameHint()}
              value={tab.form.ap_ssid}
              onInput={(event) => tab.setForm((draft) => { draft.ap_ssid = event.currentTarget.value; })}
            />
            <TextInput
              type="password"
              label={t('apPassword')}
              autocomplete="new-password"
              hint={t('apPasswordHint') as string}
              value={tab.form.ap_password}
              onInput={(event) => tab.setForm((draft) => { draft.ap_password = event.currentTarget.value; })}
            />
            <SelectInput
              label={t('apBehavior')}
              value={tab.form.ap_behavior}
              onInput={(event) => tab.setForm((draft) => { draft.ap_behavior = event.currentTarget.value; })}
            >
              <option value="keep">{t('apBehaviorKeep') as string}</option>
              <option value="close_on_sta">{t('apBehaviorCloseOnSta') as string}</option>
            </SelectInput>
          </div>
        </StaticConfigBlock>
        <Show when={componentAvailable('system_ui')}>
          <StaticConfigBlock title={t('sectionDisplay') as string}>
            <SelectInput
              label={t('displayLanguage') as string}
              hint={t('displayLanguageHint') as string}
              value={tab.form.ui_language}
              onInput={(event) => tab.setForm((draft) => { draft.ui_language = event.currentTarget.value; })}
            >
              <For each={LOCALES}>
                {(locale) => <option value={locale.id}>{locale.label}</option>}
              </For>
            </SelectInput>
          </StaticConfigBlock>
        </Show>
        <CollapsibleConfigBlock title={t('sectionAdvanced') as string} defaultOpen={false}>
          <div class="pt-2">
            <TextInput
              full
              label={t('timezone')}
              placeholder={t('timezonePlaceholder') as string}
              hint={timezoneHint()}
              value={tab.form.time_timezone}
              onInput={(event) => tab.setForm((draft) => { draft.time_timezone = event.currentTarget.value; })}
            />
          </div>
        </CollapsibleConfigBlock>
      </fieldset>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving() || tab.loading()}
        onSave={() => tab.save().catch(() => undefined)}
        onDiscard={tab.discard}
        note={t('configAutoApply') as string}
      />
      <ConfigApplyStatus groups={['wifi', 'time', 'system_ui']} excludeFailed={['wifi']} />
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
