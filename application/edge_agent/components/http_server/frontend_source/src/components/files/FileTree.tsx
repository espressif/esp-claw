import { ChevronDown, Folder } from '../ui/icons';
import { createMemo, createSignal, For, onCleanup, Show } from 'solid-js';
import { fetchFileList, type FileEntry } from '../../api/client';
import { t } from '../../i18n';
import { pushToast } from '../../state/toast';

export function parentOf(path: string) {
  return path.slice(0, path.lastIndexOf('/')) || '/';
}

export function joinPath(base: string, name: string) {
  return base === '/' ? '/' + name : base + '/' + name;
}

// One page-local cache feeds both panes. Never enumerate unopened subdirectories.
export function createDirectories() {
  const [path, setPath] = createSignal('/');
  const [cache, setCache] = createSignal(new Map<string, FileEntry[]>());
  const [expanded, setExpanded] = createSignal(new Set<string>());
  const [pending, setPending] = createSignal('');
  let request: AbortController | undefined;
  let navigateToPending = false;
  let disposed = false;
  onCleanup(() => {
    disposed = true;
    request?.abort();
  });

  const load = async (dir: string, navigate = true, refresh = false) => {
    if (disposed) return;
    // Opening a folder while it is expanding should reuse the same paged read.
    if (!refresh && dir === pending()) {
      navigateToPending ||= navigate;
      return;
    }
    request?.abort();
    const controller = new AbortController();
    request = controller;
    navigateToPending = navigate;
    setPending(dir);
    try {
      if (refresh || !cache().has(dir)) {
        const { entries } = await fetchFileList(dir, controller.signal);
        if (controller.signal.aborted) return;
        entries.sort((a, b) => a.name.localeCompare(b.name));
        setCache(new Map(cache()).set(dir, entries));
      }
      if (refresh) return;
      const next = new Set(expanded()).add(dir);
      if (navigateToPending) {
        setPath(dir);
        for (let p = dir; p !== '/'; p = parentOf(p)) next.add(parentOf(p));
      }
      setExpanded(next);
    } catch (err) {
      if (!controller.signal.aborted) pushToast((err as Error).message, 'error');
    } finally {
      if (!controller.signal.aborted) setPending('');
    }
  };

  const reload = (dir = path()) => {
    // Invalidate descendants after recursive uploads/deletes, but keep the
    // current listing until its replacement arrives.
    if (dir === path()) {
      const next = new Map(cache());
      for (const key of next.keys()) {
        if (key !== dir && key.startsWith(joinPath(dir, ''))) next.delete(key);
      }
      setCache(next);
    }
    return load(dir, false, true);
  };

  const toggle = (dir: string) => {
    if (!expanded().has(dir) || !cache().has(dir)) return load(dir, false);
    const next = new Set(expanded());
    next.delete(dir);
    setExpanded(next);
  };
  return { path, cache, pending, expanded, toggle, load, reload };
}

export function FileTree(props: {
  dirs: ReturnType<typeof createDirectories>;
  navigate: (path: string) => void;
}) {
  const dirs = props.dirs;
  function Branch(node: { path: string; name: string }) {
    const children = createMemo(() =>
      dirs
        .cache()
        .get(node.path)
        ?.filter((item) => item.is_dir),
    );
    const open = () => dirs.expanded().has(node.path) && !!children()?.length;
    return (
      <li>
        <div class={['flex', { 'file-active': dirs.path() === node.path }]}>
          <button
            class="shell-icon"
            aria-label={node.name}
            aria-expanded={open() ? 'true' : 'false'}
            disabled={!!dirs.pending() || children()?.length === 0}
            onClick={() => dirs.toggle(node.path)}
          >
            <ChevronDown
              size={15}
              class={children()?.length === 0 ? 'invisible' : open() ? '' : '-rotate-90'}
            />
          </button>
          <button class="flex items-center gap-2 flex-1" onClick={() => props.navigate(node.path)}>
            <Folder size={17} class="file-folder" />
            {node.name}
          </button>
        </div>
        <Show when={open()}>
          <ul>
            <For each={children()}>{(entry) => <Branch path={entry.path} name={entry.name} />}</For>
          </ul>
        </Show>
      </li>
    );
  }
  return (
    <ul class="file-tree">
      <Branch path="/" name={t('fileRoot')} />
    </ul>
  );
}
