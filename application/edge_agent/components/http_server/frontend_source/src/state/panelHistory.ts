type HistoryState = Record<string, unknown> | null;
export type PanelHistoryHost = {
  state: () => HistoryState;
  push: (state: HistoryState) => void;
  replace: (state: HistoryState) => void;
  back: () => void;
  subscribe: (listener: () => void) => () => void;
};
const PANEL_KEY = '__espClawPanel';
let sequence = 0;

/** A mobile panel owns one history entry, so Back dismisses it before leaving the page. */
export function createPanelHistory(host: PanelHistoryHost, changed: (open: boolean) => void) {
  const token = `panel-${++sequence}`;
  let active = false;
  let closing = false;
  let continuation: (() => void) | undefined;
  const ownsEntry = () => host.state()?.[PANEL_KEY] === token;
  const finish = () => {
    active = false;
    closing = false;
    changed(false);
    const next = continuation;
    continuation = undefined;
    next?.();
  };
  const unsubscribe = host.subscribe(() => {
    if (active && !ownsEntry()) finish();
  });
  return {
    show() {
      if (active) return;
      host.push({ ...host.state(), [PANEL_KEY]: token });
      active = true;
      changed(true);
    },
    close(next?: () => void) {
      if (!active) {
        next?.();
        return;
      }
      if (closing) return;
      continuation = next;
      if (ownsEntry()) {
        closing = true;
        host.back();
      } else finish();
    },
    dispose() {
      unsubscribe();
      continuation = undefined;
      if (active && ownsEntry()) {
        const state = { ...host.state() };
        delete state[PANEL_KEY];
        host.replace(state);
      }
      active = false;
    },
  };
}
