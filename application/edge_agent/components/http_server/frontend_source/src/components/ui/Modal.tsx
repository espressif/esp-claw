import type { JSX } from '@solidjs/web';
import { Show, createUniqueId, type ParentComponent } from 'solid-js';
import { X } from './icons';
import { t } from '../../i18n';
import { DialogFrame } from './DialogFrame';

type ModalProps = {
  open: boolean;
  onClose: () => void;
  title?: JSX.Element;
  subtitle?: JSX.Element;
  actions?: JSX.Element;
  widthClass?: string;
  class?: string;
};

export const Modal: ParentComponent<ModalProps> = (props) => {
  const titleId = createUniqueId();
  return (
    <DialogFrame
      open={props.open}
      onClose={props.onClose}
      class={`app-modal ${props.widthClass ?? 'w-full max-w-3xl'} ${props.class ?? ''}`}
      labelledBy={titleId}
    >
      <div class="modal-header">
        <div class="min-w-0 flex-1">
          <h2 id={titleId} class="m-0 text-base font-semibold">
            {props.title ?? t('moreOptions')}
          </h2>
          <Show when={props.subtitle}>
            <div class="modal-subtitle">{props.subtitle}</div>
          </Show>
        </div>
        <button
          type="button"
          class="shell-icon"
          aria-label={t('closeDialog')}
          onClick={props.onClose}
        >
          <X size={19} />
        </button>
      </div>
      <div class="modal-body">{props.children}</div>
      <Show when={props.actions}>
        <div class="modal-actions">{props.actions}</div>
      </Show>
    </DialogFrame>
  );
};
