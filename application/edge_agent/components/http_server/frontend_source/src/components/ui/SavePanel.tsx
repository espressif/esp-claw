import { Portal, type JSX } from '@solidjs/web';
import { Show, type Component } from 'solid-js';
import { Button } from './Button';
import { t } from '../../i18n';
import { useShell } from '../layout/ShellContext';
import { createCompactLayout } from '../../state/responsive';

type SavePanelProps = {
  dirty: boolean;
  saving: boolean;
  onSave: () => void;
  onDiscard?: () => void;
  message?: JSX.Element;
  note?: JSX.Element;
  saveLabel?: string;
};

export const SavePanel: Component<SavePanelProps> = (props) => {
  const shell = useShell();
  const compact = createCompactLayout();
  const visible = () => !compact() || props.dirty || props.saving || !!props.message;
  const actions = () => (
    <div class="save-panel" aria-busy={props.saving ? 'true' : 'false'}>
      <div class="save-panel-context">
        <Show when={props.dirty}>
          <span class="text-[var(--color-orange)]">{t('unsavedIndicator')}</span>
        </Show>
        <Show when={props.message}>{props.message}</Show>
        <Show when={props.note}>
          <span class="save-panel-note">{props.note}</span>
        </Show>
      </div>
      <div class="save-panel-buttons">
        <Show when={props.onDiscard}>
          <Button
            variant="secondary"
            disabled={props.saving || !props.dirty}
            onClick={props.onDiscard}
          >
            {t('discardBtn')}
          </Button>
        </Show>
        <Button variant="primary" onClick={props.onSave} disabled={props.saving || !props.dirty}>
          {props.saving ? '…' : (props.saveLabel ?? t('saveTabBtn'))}
        </Button>
      </div>
    </div>
  );
  return (
    <>
      <Show when={compact() && !visible() && props.note}>
        <p class="save-idle-note">{props.note}</p>
      </Show>
      <Show when={visible()}>
        <Show when={shell?.footer()} fallback={actions()}>
          {(mount) => <Portal mount={mount()}>{actions()}</Portal>}
        </Show>
      </Show>
    </>
  );
};
