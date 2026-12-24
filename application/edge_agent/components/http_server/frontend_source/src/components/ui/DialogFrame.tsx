import { Show, createEffect, onCleanup, type ParentComponent } from 'solid-js';
import { Portal } from '@solidjs/web';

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
  // A drag that starts inside and ends on the backdrop still dispatches click on the dialog.
  let pressedOutside = false;
  const outside = (event: MouseEvent) => {
    if (event.target !== element) return false;
    const bounds = element.getBoundingClientRect();
    return (
      event.clientX < bounds.left ||
      event.clientX > bounds.right ||
      event.clientY < bounds.top ||
      event.clientY > bounds.bottom
    );
  };
  createEffect(
    () => props.open,
    (open) => {
      if (open && !element.open) element.showModal();
      else if (!open && element.open) element.close();
    },
  );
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
        onPointerDown={(event) => {
          pressedOutside = outside(event);
        }}
        onClick={(event) => {
          const close = pressedOutside && outside(event);
          pressedOutside = false;
          if (close) props.onClose();
        }}
      >
        <Show when={props.open}>{props.children}</Show>
      </dialog>
    </Portal>
  );
};
