import { Button } from '../components/ui/Button';
import { ConfigApplyStatus } from '../components/ui/ConfigApplyStatus';
import { For, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import { appConfig, componentAvailable } from '../state/config';
import type { AppConfig } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Switch } from '../components/ui/Switch';
import { Banner } from '../components/ui/Banner';
import { SavePanel } from '../components/ui/SavePanel';

type ServiceForm = Pick<
  AppConfig,
  'scheduler_enabled' | 'time_sync_enabled' | 'mcp_server_enabled'
>;
const entries = [
  { key: 'scheduler_enabled', label: 'serviceScheduler', component: 'scheduler' },
  { key: 'time_sync_enabled', label: 'serviceTimeSync', component: 'time_sync' },
  { key: 'mcp_server_enabled', label: 'serviceMcpServer', component: 'mcp_server' },
] as const;

export const ServicesPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<ServiceForm>({
    tab: 'services',
    groups: ['services'],
    toForm: (config) => ({
      scheduler_enabled: config.scheduler_enabled ?? 'true',
      time_sync_enabled: config.time_sync_enabled ?? 'true',
      mcp_server_enabled: config.mcp_server_enabled ?? 'true',
    }),
    fromForm: (form) => ({ ...form }),
  });
  const save = async () => {
    await tab.save();
  };
  return (
    <TabShell>
      <PageHeader
        title={t('navServices') as string}
        description={t('servicesDescription') as string}
      />
      <Show when={tab.error()}>
        <div class="page-inset pt-4">
          <Banner kind="error" message={tab.error() ?? undefined} />
        </div>
      </Show>
      <Show when={appConfig().runtime_format !== undefined && appConfig().runtime_format !== '2'}>
        <div class="page-inset pt-4">
          <Banner kind="info" message={t('migrationRequired') as string} />
        </div>
      </Show>
      <div class="page-section space-y-5">
        <For each={entries}>
          {(entry) => (
            <Switch
              label={t(entry.label) as string}
              hint={
                !componentAvailable(entry.component)
                  ? (t('configNotCompiled') as string)
                  : entry.key === 'mcp_server_enabled'
                    ? (t('serviceMcpHint') as string)
                    : undefined
              }
              disabled={!componentAvailable(entry.component)}
              checked={componentAvailable(entry.component) && tab.form[entry.key] === 'true'}
              onChange={(value) => tab.setForm(entry.key, value ? 'true' : 'false')}
            />
          )}
        </For>
      </div>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => save().catch(() => undefined)}
        onDiscard={tab.discard}
        note={t('configAutoApply') as string}
      />
      <ConfigApplyStatus groups={['services']} />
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
