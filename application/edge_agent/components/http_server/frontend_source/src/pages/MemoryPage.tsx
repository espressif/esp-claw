import {
  createEffect,
  createSignal,
  createStore,
  For,
  onSettled,
  Show,
  type Component,
} from 'solid-js';
import { t, tf } from '../i18n';
import {
  ApiError,
  fetchFileContent,
  fetchFileList,
  saveFileContent,
  type FileEntry,
} from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock } from '../components/ui/ConfigBlocks';
import { Button } from '../components/ui/Button';
import { Banner } from '../components/ui/Banner';
import { markDirty } from '../state/dirty';
import { SavePanel } from '../components/ui/SavePanel';
import { pushToast } from '../state/toast';
import { byteLength } from '../state/automation';
import {
  formatMemoryGroups,
  LONG_TERM_AGENT_DIR,
  LONG_TERM_GLOBAL_JOURNAL,
  LONG_TERM_JOURNAL_FILE,
  PROFILE_DIR,
  PROFILE_MAX_BYTES,
  replayJournal,
  type MemoryGroup,
} from '../state/memory';

type ProfileFile = {
  path: string;
  titleKey: 'memoryCardSoul' | 'memoryCardIdentity' | 'memoryCardUserInfo';
};

const PROFILE_FILES: ProfileFile[] = [
  { path: `${PROFILE_DIR}/soul.md`, titleKey: 'memoryCardSoul' },
  { path: `${PROFILE_DIR}/identity.md`, titleKey: 'memoryCardIdentity' },
  { path: `${PROFILE_DIR}/user.md`, titleKey: 'memoryCardUserInfo' },
];

type ProfileStateItem = {
  baseline: string;
  current: string;
  loading: boolean;
  saving: boolean;
  error: string | null;
};

function initialState(): Record<string, ProfileStateItem> {
  const out: Record<string, ProfileStateItem> = {};
  for (const file of PROFILE_FILES) {
    out[file.path] = {
      baseline: '',
      current: '',
      loading: false,
      saving: false,
      error: null,
    };
  }
  return out;
}

async function listEntries(path: string): Promise<FileEntry[]> {
  try {
    return (await fetchFileList(path)).entries ?? [];
  } catch (err) {
    if (err instanceof ApiError && err.status === 404) return [];
    throw err;
  }
}

async function readJournal(path: string) {
  const { content, missing } = await fetchFileContent(path, { allowMissing: true });
  return missing ? [] : replayJournal(content);
}

export const MemoryPage: Component = () => {
  const [state, setState] = createStore<Record<string, ProfileStateItem>>(initialState());
  const [longTerm, setLongTerm] = createStore({
    text: '',
    loading: false,
    error: null as string | null,
  });
  const [globalError, setGlobalError] = createSignal<string | null>(null);
  const [refreshing, setRefreshing] = createSignal(false);
  const saving = () => PROFILE_FILES.some((file) => state[file.path]!.saving);

  const isDirty = () =>
    PROFILE_FILES.some((file) => state[file.path]!.current !== state[file.path]!.baseline);

  createEffect(isDirty, (dirty) => {
    markDirty('memory', dirty);
  });

  onSettled(() => () => markDirty('memory', false));

  const loadLongTerm = async () => {
    if (longTerm.loading) return;
    setLongTerm((draft) => {
      draft.loading = true;
      draft.error = null;
    });
    try {
      const groups: MemoryGroup[] = [
        {
          scope: t('memoryScopeGlobal') as string,
          items: await readJournal(LONG_TERM_GLOBAL_JOURNAL),
        },
      ];
      for (const entry of await listEntries(LONG_TERM_AGENT_DIR)) {
        if (!entry.is_dir) continue;
        const journal = `${LONG_TERM_AGENT_DIR}/${entry.name}/${LONG_TERM_JOURNAL_FILE}`;
        groups.push({ scope: entry.name, items: await readJournal(journal) });
      }
      setLongTerm((draft) => {
        draft.text = formatMemoryGroups(groups);
        draft.loading = false;
      });
    } catch (err) {
      setLongTerm((draft) => {
        draft.error = (err as Error).message;
        draft.loading = false;
      });
    }
  };

  const loadAll = async () => {
    if (saving() || refreshing()) return;
    if (isDirty() && !window.confirm(t('unsavedConfirmLeave'))) return;
    setGlobalError(null);
    setRefreshing(true);
    try {
      const names = new Set((await listEntries(PROFILE_DIR)).map((entry) => entry.name));
      for (const file of PROFILE_FILES) {
        const fileName = file.path.split('/').pop()!;
        const content = names.has(fileName) ? (await fetchFileContent(file.path)).content : '';
        setState((draft) => {
          Object.assign(draft[file.path]!, { baseline: content, current: content, error: null });
        });
      }
      await loadLongTerm();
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
    setState((draft) => {
      draft[path]!.loading = true;
      draft[path]!.error = null;
    });
    try {
      const { content } = await fetchFileContent(path, { allowMissing: true });
      setState((draft) => {
        Object.assign(draft[path]!, {
          baseline: content,
          current: content,
          loading: false,
          error: null,
        });
      });
    } catch (err) {
      setState((draft) => {
        draft[path]!.error = (err as Error).message;
        draft[path]!.loading = false;
      });
    }
  };

  const saveOne = async (path: string) => {
    const content = state[path]!.current;
    if (byteLength(content) > PROFILE_MAX_BYTES) {
      const message = tf('memoryTooLarge', { max: PROFILE_MAX_BYTES }) as string;
      setState((draft) => { draft[path]!.error = message; });
      pushToast(message, 'error');
      return false;
    }
    setState((draft) => {
      draft[path]!.saving = true;
      draft[path]!.error = null;
    });
    try {
      await saveFileContent(path, content);
      setState((draft) => { draft[path]!.baseline = content; });
      return true;
    } catch (err) {
      setState((draft) => { draft[path]!.error = (err as Error).message; });
      pushToast((err as Error).message, 'error');
      return false;
    } finally {
      setState((draft) => { draft[path]!.saving = false; });
    }
  };

  const saveAll = async () => {
    if (saving() || refreshing()) return;
    for (const file of PROFILE_FILES) {
      if (state[file.path]!.current !== state[file.path]!.baseline && !(await saveOne(file.path)))
        return;
    }
    pushToast(t('fileEditorSaved'), 'success');
  };
  const discardAll = () => {
    setState((draft) => {
      for (const file of PROFILE_FILES) draft[file.path]!.current = draft[file.path]!.baseline;
    });
  };

  onSettled(() => void loadAll());

  const editorClass =
    'memory-editor w-full min-h-[220px] rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] p-3 text-[0.88rem] leading-6 font-mono text-[var(--color-text-primary)] focus:outline-none focus:border-[rgba(232,54,45,0.4)]';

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
        <CollapsibleConfigBlock
          title={t('memoryCardLongTerm') as string}
          defaultOpen
          headerEnd={
            <Button
              size="sm"
              variant="secondary"
              onClick={() => void loadLongTerm()}
              disabled={longTerm.loading || refreshing()}
            >
              {t('memoryRefresh')}
            </Button>
          }
        >
          <div class="flex flex-col gap-3 pt-2">
            <Show when={longTerm.error}>
              <Banner kind="error" message={longTerm.error ?? undefined} />
            </Show>
            <Show
              when={longTerm.text}
              fallback={
                <div class="rounded-[var(--radius-sm)] border border-dashed border-[var(--color-border-subtle)] bg-white/[0.02] p-3 text-[0.82rem] text-[var(--color-text-muted)]">
                  {t('memoryMissing')}
                </div>
              }
            >
              <textarea
                spellcheck={false}
                aria-label={t('memoryCardLongTerm')}
                readonly
                class={`${editorClass} min-h-[300px]`}
                value={longTerm.text}
              />
            </Show>
          </div>
        </CollapsibleConfigBlock>
        <For each={PROFILE_FILES}>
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
                  <textarea
                    spellcheck={false}
                    aria-label={t(file.titleKey)}
                    disabled={refreshing() || data().loading}
                    class={editorClass}
                    value={data().current}
                    onInput={(event) => setState((draft) => { draft[file.path]!.current = event.currentTarget.value; })}
                  />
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
