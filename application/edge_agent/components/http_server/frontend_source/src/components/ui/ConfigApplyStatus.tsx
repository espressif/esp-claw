import { For, Show, type Component } from 'solid-js';
import type { ConfigComponent, ConfigGroup } from '../../api/client';
import { configApplying, appConfigProviders } from '../../state/config';
import { t } from '../../i18n';
export const ConfigApplyStatus: Component<{ groups: ConfigGroup[]; excludeFailed?: ConfigComponent[] }> = (props) => {
  const relevant = () =>
    Object.values(appConfigProviders()).filter((item) => props.groups.includes(item.group));
  const pending = () => relevant().filter((item) => item.state === 'requires_restart');
  const inactive = () => relevant().some((item) => item.state === 'saved');
  const failed = () => relevant().filter((item) => item.state === 'failed' && !props.excludeFailed?.includes(item.id));
  return (
    <div class="page-inset py-2 text-xs text-[var(--color-text-muted)]" aria-live="polite">
      <Show when={configApplying()}>{t('configApplying')}</Show>
      <Show when={pending().length > 0}>
        <p>{t('configRestartRequired')}</p>
      </Show>
      <Show when={inactive()}>
        <p>{t('configInactive')}</p>
      </Show>
      <For each={failed()}>
        {(item) => (
          <p role="alert">
            {item.id}: {item.error}
          </p>
        )}
      </For>
    </div>
  );
};
