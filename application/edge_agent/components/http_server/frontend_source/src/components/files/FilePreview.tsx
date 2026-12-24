import { HardDriveDownload, X } from '../ui/icons';
import { createEffect, createSignal, onCleanup, Show } from 'solid-js';
import { fetchFileContent, fileUrl, saveFileContent, type FileEntry } from '../../api/client';
import { t } from '../../i18n';
import { formatBytes } from '../../state/deviceStats';
import { useDirtyTracker } from '../../state/dirty';
import { pushToast } from '../../state/toast';
import { Button } from '../ui/Button';
import { Modal } from '../ui/Modal';

const AUTO_PREVIEW_BYTES = 64 * 1024;
export const TEXT_FILE = /\.(md|json|txt|jsonl|jsonc|lua|log)$/i;
export type FileView = 'preview' | 'editor';

// The keyed selection owns one read, shared by the preview and full editor.
export function FilePreview(props: {
  entry: FileEntry;
  view: FileView;
  setView: (view: FileView) => void;
  writable: boolean;
  close: () => void;
  saved: () => void;
}) {
  const entry = props.entry;
  const text = TEXT_FILE.test(entry.name);
  const [baseline, setBaseline] = createSignal<string>();
  const [content, setContent] = createSignal('');
  const [error, setError] = createSignal('');
  const [saving, setSaving] = createSignal(false);
  const [loading, setLoading] = createSignal(false);
  const dirty = () => baseline() !== undefined && baseline() !== content();
  const discard = () => !dirty() || window.confirm(t('unsavedConfirmLeave'));
  const controller = new AbortController();
  useDirtyTracker('files', dirty);
  onCleanup(() => controller.abort());

  const read = async () => {
    if (!discard()) return;
    setLoading(true);
    setError('');
    try {
      const result = await fetchFileContent(entry.path, { signal: controller.signal });
      setBaseline(result.content);
      setContent(result.content);
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setLoading(false);
    }
  };
  createEffect(
    () =>
      text &&
      baseline() === undefined &&
      !loading() &&
      !error() &&
      (props.view === 'editor' || (props.view === 'preview' && entry.size <= AUTO_PREVIEW_BYTES)),
    (shouldRead) => {
      if (shouldRead) void read();
    },
  );

  const save = async () => {
    if (!props.writable || !dirty() || saving() || loading()) return;
    const submitted = content();
    setSaving(true);
    setError('');
    try {
      await saveFileContent(entry.path, submitted);
      setBaseline(submitted);
      props.saved();
      pushToast(t('fileEditorSaved'), 'success');
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setSaving(false);
    }
  };
  return (
    <>
      <Show when={props.view === 'preview'}>
        <section class="file-preview">
          <div class="file-bar">
            <strong class="truncate mr-auto">{entry.name}</strong>
            <a href={fileUrl(entry.path)} download={entry.name}>
              <HardDriveDownload size={17} />
              {t('fileDownload')}
            </a>
            <Show when={text}>
              <button class="file-open" onClick={() => props.setView('editor')}>
                {props.writable ? t('fileEdit') : t('filePreview')}
              </button>
            </Show>
            <button aria-label={t('closeDialog')} onClick={props.close}>
              <X size={18} />
            </button>
          </div>
          <pre>
            {error() ||
              (loading()
                ? t('statusLoading')
                : (baseline() ?? `${entry.path} · ${formatBytes(entry.size)}`))}
          </pre>
        </section>
      </Show>
      <Modal
        open={props.view === 'editor'}
        class="file-editor-modal"
        title={props.writable ? t('fileEditorTitle') : t('filePreview')}
        subtitle={entry.path}
        onClose={() => {
          if (!saving() && discard()) props.close();
        }}
        actions={
          <>
            <Button size="sm" onClick={read} disabled={loading() || saving()}>
              {t('fileRefresh')}
            </Button>
            <Show when={props.writable}>
              <Button
                size="sm"
                variant="primary"
                disabled={!dirty() || loading() || saving()}
                onClick={save}
              >
                {saving() ? '…' : t('fileEditorSave')}
              </Button>
            </Show>
          </>
        }
      >
        <div class="file-editor-content">
          <Show when={error()}>
            <div class="text-danger" role="alert">
              {error()}
            </div>
          </Show>
          <textarea
            class="file-editor-input"
            aria-label={entry.name}
            spellcheck={false}
            disabled={loading() || baseline() === undefined}
            readonly={!props.writable}
            value={content()}
            onInput={(event) => setContent(event.currentTarget.value)}
          />
        </div>
      </Modal>
    </>
  );
}
