import { createEffect, createSignal, createUniqueId, Show } from 'solid-js';
import { Portal, type JSX } from '@solidjs/web';

type PopupMenuProps = {
  label: string;
  triggerClass?: string;
  trigger: JSX.Element;
  open?: boolean;
  onOpenChange?: (open: boolean) => void;
  children: (close: (restoreFocus?: boolean) => void) => JSX.Element;
};

const VIEWPORT_MARGIN = 8;
const TRIGGER_GAP = 6;
const MENU_MIN_WIDTH = 200;
const MENU_ITEMS =
  '[role="menuitem"]:not([disabled]):not([aria-disabled="true"]), [role="menuitemradio"]:not([disabled]):not([aria-disabled="true"])';

/** Render outside scroll containers so the menu is not clipped by the list. */
export function PopupMenu(props: PopupMenuProps) {
  const id = createUniqueId();
  const [internalOpen, setInternalOpen] = createSignal(false);
  const isOpen = () => props.open ?? internalOpen();
  let trigger!: HTMLButtonElement;
  let menu!: HTMLDivElement;
  let focusLast = false;

  const setOpen = (open: boolean) => {
    if (props.open === undefined) setInternalOpen(open);
    props.onOpenChange?.(open);
  };
  const close = (restoreFocus = false) => {
    setOpen(false);
    if (restoreFocus) trigger.focus();
  };

  createEffect(
    () => isOpen(),
    (open) => {
      if (!open) return;
      let frame = 0;
      const position = () => {
        const viewport = window.visualViewport;
        const viewportLeft = viewport?.offsetLeft ?? 0;
        const viewportTop = viewport?.offsetTop ?? 0;
        const viewportWidth = viewport?.width ?? window.innerWidth;
        const viewportHeight = viewport?.height ?? window.innerHeight;
        const anchor = trigger.getBoundingClientRect();
        const maxWidth = Math.max(0, viewportWidth - 2 * VIEWPORT_MARGIN);
        menu.style.minWidth = `${Math.min(MENU_MIN_WIDTH, maxWidth)}px`;
        menu.style.maxWidth = `${maxWidth}px`;
        menu.style.maxHeight = '';
        const rect = menu.getBoundingClientRect();
        const below = viewportTop + viewportHeight - anchor.bottom - TRIGGER_GAP - VIEWPORT_MARGIN;
        const above = anchor.top - viewportTop - TRIGGER_GAP - VIEWPORT_MARGIN;
        const placeBelow = rect.height <= below || below >= above;
        const maxHeight = Math.max(0, placeBelow ? below : above);
        const height = Math.min(rect.height, maxHeight);
        const left = Math.max(
          viewportLeft + VIEWPORT_MARGIN,
          Math.min(
            anchor.right - rect.width,
            viewportLeft + viewportWidth - rect.width - VIEWPORT_MARGIN,
          ),
        );
        menu.style.left = `${left}px`;
        menu.style.top = `${placeBelow ? anchor.bottom + TRIGGER_GAP : anchor.top - TRIGGER_GAP - height}px`;
        menu.style.maxHeight = `${maxHeight}px`;
        menu.style.visibility = 'visible';
      };
      frame = requestAnimationFrame(() => {
        position();
        const items = menu.querySelectorAll<HTMLElement>(MENU_ITEMS);
        items[focusLast ? items.length - 1 : 0]?.focus();
        focusLast = false;
      });
      const onPointerDown = (event: PointerEvent) => {
        const target = event.target;
        if (target instanceof Node && !trigger.contains(target) && !menu.contains(target)) close();
      };
      const onFocusIn = (event: FocusEvent) => {
        const target = event.target;
        if (target instanceof Node && !trigger.contains(target) && !menu.contains(target)) close();
      };
      const onKeyDown = (event: KeyboardEvent) => {
        if (event.key === 'Escape') {
          event.preventDefault();
          event.stopPropagation();
          close(true);
          return;
        }
        if (event.key === 'Tab') {
          close(true);
          return;
        }
        if (!['ArrowDown', 'ArrowUp', 'Home', 'End'].includes(event.key)) return;
        const items = Array.from(menu.querySelectorAll<HTMLElement>(MENU_ITEMS));
        if (!items.length) return;
        event.preventDefault();
        const current = items.indexOf(document.activeElement as HTMLElement);
        const index =
          event.key === 'Home'
            ? 0
            : event.key === 'End'
              ? items.length - 1
              : event.key === 'ArrowDown'
                ? (current + 1) % items.length
                : current < 0
                  ? items.length - 1
                  : (current - 1 + items.length) % items.length;
        items[index]?.focus();
      };
      const onScroll = (event: Event) => {
        if (event.target instanceof Node && menu.contains(event.target)) return;
        close();
      };
      document.addEventListener('pointerdown', onPointerDown, true);
      document.addEventListener('focusin', onFocusIn, true);
      document.addEventListener('keydown', onKeyDown, true);
      window.addEventListener('resize', position);
      window.addEventListener('scroll', onScroll, true);
      window.visualViewport?.addEventListener('resize', position);
      window.visualViewport?.addEventListener('scroll', position);
      return () => {
        cancelAnimationFrame(frame);
        document.removeEventListener('pointerdown', onPointerDown, true);
        document.removeEventListener('focusin', onFocusIn, true);
        document.removeEventListener('keydown', onKeyDown, true);
        window.removeEventListener('resize', position);
        window.removeEventListener('scroll', onScroll, true);
        window.visualViewport?.removeEventListener('resize', position);
        window.visualViewport?.removeEventListener('scroll', position);
        focusLast = false;
      };
    },
  );

  return (
    <>
      <button
        ref={trigger}
        type="button"
        class={props.triggerClass}
        aria-label={props.label}
        aria-haspopup="menu"
        aria-controls={isOpen() ? id : undefined}
        aria-expanded={isOpen() ? 'true' : 'false'}
        onClick={() => setOpen(!isOpen())}
        onKeyDown={(event) => {
          if (!isOpen() && (event.key === 'ArrowDown' || event.key === 'ArrowUp')) {
            event.preventDefault();
            focusLast = event.key === 'ArrowUp';
            setOpen(true);
          }
        }}
      >
        {props.trigger}
      </button>
      <Show when={isOpen()}>
        <Portal>
          <div ref={menu} id={id} class="shell-menu" role="menu" aria-label={props.label}>
            {props.children(close)}
          </div>
        </Portal>
      </Show>
    </>
  );
}
