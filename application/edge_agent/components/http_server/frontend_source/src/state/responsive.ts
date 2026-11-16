import { createSignal, onCleanup, onMount } from 'solid-js';
import { createPanelHistory } from './panelHistory';

export const COMPACT_MEDIA = '(max-width: 1023px)';

export function createCompactLayout() {
  const media = window.matchMedia(COMPACT_MEDIA);
  const [compact, setCompact] = createSignal(media.matches);
  const update = () => setCompact(media.matches);
  media.addEventListener('change', update);
  onCleanup(() => media.removeEventListener('change', update));
  return compact;
}

export function createMobilePanel() {
  const [open, setOpen] = createSignal(false);
  const panel = createPanelHistory(
    {
      state: () => window.history.state,
      push: (state) => window.history.pushState(state, ''),
      replace: (state) => window.history.replaceState(state, ''),
      back: () => window.history.back(),
      subscribe: (listener) => {
        window.addEventListener('popstate', listener);
        return () => window.removeEventListener('popstate', listener);
      },
    },
    setOpen,
  );
  onCleanup(() => panel.dispose());
  return { open, show: () => panel.show(), close: (next?: () => void) => panel.close(next) };
}

/** Keep every page and portal in the same visible viewport, including when the keyboard is open. */
export function installViewport() {
  onMount(() => {
    const root = document.documentElement;
    const viewport = window.visualViewport;
    let frame = 0;
    let revealFrame = 0;
    let previousHeight = window.innerHeight;
    let baseline = window.innerHeight;
    let width = window.innerWidth;
    const editable = () => {
      const element = document.activeElement;
      return (
        element instanceof HTMLTextAreaElement ||
        (element instanceof HTMLInputElement &&
          !['checkbox', 'radio', 'button', 'file', 'range'].includes(element.type)) ||
        (element instanceof HTMLElement && element.isContentEditable)
      );
    };
    const update = () => {
      cancelAnimationFrame(frame);
      frame = requestAnimationFrame(() => {
        if (viewport && Math.abs(viewport.scale - 1) > 0.05) return; // Preserve pinch zoom.
        const height = viewport?.height ?? window.innerHeight;
        if (!editable() || Math.abs(width - window.innerWidth) > 80) baseline = window.innerHeight;
        width = window.innerWidth;
        root.style.setProperty('--app-height', `${Math.round(height)}px`);
        root.style.setProperty('--app-top', `${Math.round(viewport?.offsetTop ?? 0)}px`);
        const keyboard = editable() && Math.max(baseline, window.innerHeight) - height > 120;
        root.dataset.keyboard = String(keyboard);
        if (keyboard && height < previousHeight) {
          cancelAnimationFrame(revealFrame);
          revealFrame = requestAnimationFrame(() => {
            const element = document.activeElement;
            if (element instanceof HTMLElement)
              element.scrollIntoView({ block: 'nearest', inline: 'nearest' });
          });
        }
        previousHeight = height;
      });
    };
    window.addEventListener('resize', update);
    viewport?.addEventListener('resize', update);
    viewport?.addEventListener('scroll', update);
    document.addEventListener('focusin', update);
    document.addEventListener('focusout', update);
    update();
    onCleanup(() => {
      cancelAnimationFrame(frame);
      cancelAnimationFrame(revealFrame);
      window.removeEventListener('resize', update);
      viewport?.removeEventListener('resize', update);
      viewport?.removeEventListener('scroll', update);
      document.removeEventListener('focusin', update);
      document.removeEventListener('focusout', update);
      root.style.removeProperty('--app-height');
      root.style.removeProperty('--app-top');
      delete root.dataset.keyboard;
    });
  });
}
