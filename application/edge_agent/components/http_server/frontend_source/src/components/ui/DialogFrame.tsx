import { Show, createEffect, onCleanup, type ParentComponent } from 'solid-js';
import { Portal } from 'solid-js/web';

type DialogFrameProps = {
  open: boolean;
  onClose: () => void;
  class: string;
  label?: string;
  labelledBy?: string;
};

/** Native modal focus, Escape handling and restoration, shared by navigation and editors. */
export const DialogFrame: ParentComponent<DialogFrameProps> = (props) => {
  let element!: HTMLDialogElement;
  createEffect(() => {
    if (props.open && !element.open) element.showModal();
    else if (!props.open && element.open) element.close();
  });
  onCleanup(() => {
    if (element.open) element.close();
  });
  return (
    <Portal>
      <dialog
        ref={element}
        class={props.class}
        aria-label={props.label}
        aria-labelledby={props.labelledBy}
        onCancel={(event) => {
          event.preventDefault();
          props.onClose();
        }}
        onClick={(event) => {
          if (event.target !== element) return;
          const bounds = element.getBoundingClientRect();
          if (
            event.clientX < bounds.left ||
            event.clientX > bounds.right ||
            event.clientY < bounds.top ||
            event.clientY > bounds.bottom
          )
            props.onClose();
        }}
      >
        <Show when={props.open}>{props.children}</Show>
      </dialog>
    </Portal>
  );
};
