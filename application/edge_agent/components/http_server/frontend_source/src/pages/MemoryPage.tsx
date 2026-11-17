import {
  createEffect,
  createSignal,
  For,
  onCleanup,
  onMount,
  Show,
  type Component,
} from 'solid-js';
import { createStore } from 'solid-js/store';
import { t } from '../i18n';
import { fetchFileContent, fetchFileList, saveFileContent, type FileEntry } from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock } from '../components/ui/ConfigBlocks';
import { Button } from '../components/ui/Button';
import { Banner } from '../components/ui/Banner';
import { markDirty } from '../state/dirty';
import { SavePanel } from '../components/ui/SavePanel';
import { pushToast } from '../state/toast';

type MemoryFile = {
  path: string;
  titleKey: 'memoryCardLongTerm' | 'memoryCardSoul' | 'memoryCardIdentity' | 'memoryCardUserInfo';
  editable: boolean;
};

const MEMORY_FILES: MemoryFile[] = [
  { path: '/memory/memory.md', titleKey: 'memoryCardLongTerm', editable: false },
  { path: '/memory/soul.md', titleKey: 'memoryCardSoul', editable: true },
  { path: '/memory/identity.md', titleKey: 'memoryCardIdentity', editable: true },
  { path: '/memory/user.md', titleKey: 'memoryCardUserInfo', editable: true },
];

type MemoryStateItem = {
  exists: boolean;
  baseline: string;
  current: string;
  loading: boolean;
  saving: boolean;
  error: string | null;
};

function initialState(): Record<string, MemoryStateItem> {
  const out: Record<string, MemoryStateItem> = {};
  for (const file of MEMORY_FILES) {
    out[file.path] = {
      exists: false,
      baseline: '',
      current: '',
      loading: false,
      saving: false,
      error: null,
    };
  }
  return out;
}

export const MemoryPage: Component = () => {
  const [state, setState] = createStore<Record<string, MemoryStateItem>>(initialState());
  const [globalError, setGlobalError] = createSignal<string | null>(null);
  const [refreshing, setRefreshing] = createSignal(false);
  const saving = () => MEMORY_FILES.some((file) => state[file.path]!.saving);

  const isDirty = () =>
    MEMORY_FILES.some((file) => state[file.path]!.current !== state[file.path]!.baseline);

  createEffect(() => {
    markDirty('memory', isDirty());
  });

  onCleanup(() => markDirty('memory', false));

  const loadAll = async () => {
    if (saving() || refreshing()) return;
    if (isDirty() && !window.confirm(t('unsavedConfirmLeave'))) return;
    setGlobalError(null);
    setRefreshing(true);
    try {
      let entries: FileEntry[] = [];
      try {
        const dir = await fetchFileList('/memory');
        entries = dir.entries ?? [];
      } catch (err) {
        if (String((err as Error).message || '').includes('404')) {
          entries = [];
        } else {
          throw err;
        }
      }
      const names = new Set(entries.map((entry) => entry.name));
      for (const file of MEMORY_FILES) {
        const fileName = file.path.split('/').pop()!;
        if (!names.has(fileName)) {
          setState(file.path, { exists: false, baseline: '', current: '', error: null });
          continue;
        }
        const { content } = await fetchFileContent(file.path);
        setState(file.path, {
          exists: true,
          baseline: content,
          current: content,
          error: null,
        });
      }
    } catch (err) {
      setGlobalError((err as Error).message);
    } finally {
      setRefreshing(false);
    }
  };

  const refreshOne = async (path: string) => {
    if (saving() || refreshing() || state[path]!.loading) return;
    if (state[path]!.current !== state[path]!.baseline && !window.confirm(t('unsavedConfirmLeave')))
      return;
    setState(path, 'loading', true);
    setState(path, 'error', null);
    try {
      const { content, missing } = await fetchFileContent(path, { allowMissing: true });
      if (missing) {
        setState(path, { exists: false, baseline: '', current: '', loading: false, error: null });
      } else {
        setState(path, {
          exists: true,
          baseline: content,
          current: content,
          loading: false,
          error: null,
        });
      }
    } catch (err) {
      setState(path, 'error', (err as Error).message);
      setState(path, 'loading', false);
    }
  };

  const saveOne = async (path: string) => {
    const content = state[path]!.current;
    setState(path, 'saving', true);
    setState(path, 'error', null);
    try {
      await saveFileContent(path, content);
      setState(path, 'baseline', content);
      setState(path, 'exists', true);
      return true;
    } catch (err) {
      setState(path, 'error', (err as Error).message);
      pushToast((err as Error).message, 'error');
      return false;
    } finally {
      setState(path, 'saving', false);
    }
  };

  const saveAll = async () => {
    if (saving() || refreshing()) return;
    for (const file of MEMORY_FILES) {
      if (
        file.editable &&
        state[file.path]!.current !== state[file.path]!.baseline &&
        !(await saveOne(file.path))
      )
        return;
    }
    pushToast(t('fileEditorSaved'), 'success');
  };
  const discardAll = () => {
    for (const file of MEMORY_FILES) setState(file.path, 'current', state[file.path]!.baseline);
  };

  onMount(() => void loadAll());

  return (
    <TabShell>
      <PageHeader
        title={t('memoryTitle') as string}
        description={t('memoryDescription') as string}
        actions={
          <Button
            size="sm"
            variant="secondary"
            onClick={loadAll}
            disabled={refreshing() || saving()}
          >
            {t('memoryRefreshAll')}
          </Button>
        }
      />
      <Show when={globalError()}>
        <div class="page-inset pt-4">
          <Banner kind="error" message={globalError() ?? undefined} />
        </div>
      </Show>
      <div class="divide-y divide-[var(--color-border-subtle)] mt-2">
        <For each={MEMORY_FILES}>
          {(file) => {
            const data = () => state[file.path]!;
            const dirty = () => data().current !== data().baseline;
            return (
              <CollapsibleConfigBlock
                title={t(file.titleKey) as string}
                defaultOpen
                headerEnd={
                  <>
                    <Show when={dirty()}>
                      <span class="text-xs text-[var(--color-orange)]">
                        {t('unsavedIndicator')}
                      </span>
                    </Show>
                    <Button
                      size="sm"
                      variant="secondary"
                      onClick={() => refreshOne(file.path)}
                      disabled={data().loading || refreshing() || saving()}
                    >
                      {t('memoryRefresh')}
                    </Button>
                  </>
                }
              >
                <div class="flex flex-col gap-3 pt-2">
                  <Show when={data().error}>
                    <Banner kind="error" message={data().error ?? undefined} />
                  </Show>
                  <Show
                    when={data().exists || file.editable}
                    fallback={
                      <div class="rounded-[var(--radius-sm)] border border-dashed border-[var(--color-border-subtle)] bg-white/[0.02] p-3 text-[0.82rem] text-[var(--color-text-muted)]">
                        {file.titleKey === 'memoryCardLongTerm'
                          ? t('memoryMissing')
                          : t('memoryAuxMissing')}
                      </div>
                    }
                  >
                    <textarea
                      spellcheck={false}
                      aria-label={t(file.titleKey)}
                      readonly={!file.editable}
                      disabled={refreshing() || data().loading}
                      class={[
                        'memory-editor w-full min-h-[220px] rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] p-3 text-[0.88rem] leading-6 font-mono text-[var(--color-text-primary)] focus:outline-none focus:border-[rgba(232,54,45,0.4)]',
                        file.titleKey === 'memoryCardLongTerm' ? 'min-h-[300px]' : '',
                      ].join(' ')}
                      value={data().current}
                      onInput={(event) => {
                        if (!file.editable) return;
                        setState(file.path, 'current', event.currentTarget.value);
                      }}
                    />
                  </Show>
                </div>
              </CollapsibleConfigBlock>
            );
          }}
        </For>
      </div>
      <SavePanel
        dirty={isDirty()}
        saving={saving() || refreshing()}
        onSave={() => void saveAll()}
        onDiscard={discardAll}
        saveLabel={t('memorySaveAll')}
      />
    </TabShell>
  );
};
