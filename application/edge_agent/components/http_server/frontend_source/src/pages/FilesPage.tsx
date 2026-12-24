import {
  ArrowUp,
  ChevronDown,
  FileText,
  Folder,
  HardDriveDownload,
  Plus,
  RefreshCw,
  Search,
  Trash2,
  Upload,
} from '../components/ui/icons';
import { createEffect, createMemo, createSignal, For, onCleanup, onSettled, Show } from 'solid-js';
import {
  createFolder,
  deletePath,
  downloadFolderTar,
  fileUrl,
  uploadFile,
  type FileEntry,
} from '../api/client';
import { FilePreview, TEXT_FILE, type FileView } from '../components/files/FilePreview';
import { createDirectories, FileTree, joinPath, parentOf } from '../components/files/FileTree';
import { Button } from '../components/ui/Button';
import { Modal } from '../components/ui/Modal';
import { t, tf } from '../i18n';
import { appStatus, reloadStatus } from '../state/config';
import { formatBytes, usedPercent } from '../state/deviceStats';
import { createCompactLayout } from '../state/responsive';
import { pushToast } from '../state/toast';
import '../styles/files.css';

type WriteAction = 'fileUpload' | 'fileUploadFolder' | 'fileCreateFolder';
type UploadItem = { file: File; relativePath: string };

// Match device path validation before issuing any writes.
function folderItems(files: File[]) {
  const paths = new Set<string>();
  const root = files[0]?.webkitRelativePath.split('/')[0];
  return files.map((file) => {
    const path = file.webkitRelativePath;
    const parts = path.split('/');
    if (
      path.includes('\\') ||
      path.includes('..') ||
      parts.length < 2 ||
      parts[0] !== root ||
      parts.some((part) => !part || part === '.') ||
      paths.has(path)
    ) {
      throw new Error(tf('fileFolderUploadInvalidPath', { path: path || file.name }));
    }
    paths.add(path);
    return { file, relativePath: path };
  });
}

function fileType(entry: FileEntry) {
  if (entry.is_dir) return t('fileTypeFolder');
  return entry.name.match(/\.([a-z0-9]{1,8})$/i)?.[1]?.toUpperCase() || t('fileTypeFile');
}

export function FilesPage() {
  const compact = createCompactLayout();
  const dirs = createDirectories();
  const [treeOpen, setTreeOpen] = createSignal(false);
  const [query, setQuery] = createSignal('');
  const [bySize, setBySize] = createSignal(false);
  const [descending, setDescending] = createSignal(false);
  const [selected, setSelected] = createSignal<FileEntry>();
  const [view, setView] = createSignal<FileView>('preview');
  const [devMode, setDevMode] = createSignal(false);
  const [action, setAction] = createSignal<WriteAction>();
  const [items, setItems] = createSignal<UploadItem[]>([]);
  const [target, setTarget] = createSignal('');
  const [writeError, setWriteError] = createSignal('');
  const [busy, setBusy] = createSignal(false);
  const [transfer, setTransfer] = createSignal<{ label: string; percent: number }>();
  const [download, setDownload] = createSignal<AbortController>();
  let fileInput!: HTMLInputElement;
  let folderInput!: HTMLInputElement;
  let list!: HTMLDivElement;
  let crumbs!: HTMLElement;
  const clear = () => setSelected(undefined);
  const entries = () => dirs.cache().get(dirs.path());
  const parts = () => dirs.path().split('/').filter(Boolean);
  const visible = createMemo(() => {
    const filter = query().trim().toLowerCase();
    const result = entries()?.filter((entry) => entry.name.toLowerCase().includes(filter)) ?? [];
    return result.sort((a, b) => {
      if (a.is_dir !== b.is_dir) return a.is_dir ? -1 : 1;
      const order = bySize() && !a.is_dir ? a.size - b.size : 0;
      return (descending() ? -1 : 1) * (order || a.name.localeCompare(b.name));
    });
  });
  const sort = (size: boolean) => {
    setDescending(size === bySize() ? !descending() : size);
    setBySize(size);
  };

  // Snapshot the DATA volume, independently of the shell's connection polls.
  const [disk, setDisk] = createSignal(appStatus()?.disk);
  const [refreshing, setRefreshing] = createSignal(false);
  const refresh = async () => {
    clear();
    void dirs.reload();
    setRefreshing(true);
    try {
      setDisk((await reloadStatus({ fresh: true })).disk);
    } catch (err) {
      pushToast((err as Error).message, 'error');
    } finally {
      setRefreshing(false);
    }
  };
  const navigate = (path: string) => {
    if (busy()) return;
    clear();
    setQuery('');
    setTreeOpen(false);
    list.scrollTop = 0;
    void dirs.load(path);
  };
  createEffect(
    () => dirs.path(),
    () => {
      crumbs.scrollLeft = crumbs.scrollWidth;
    },
  );
  onSettled(() => void dirs.load('/'));
  onCleanup(() => download()?.abort());

  const select = (entry: FileEntry) => {
    if (entry.is_dir) return navigate(entry.path);
    if (busy() || dirs.pending()) return;
    setView(compact() && TEXT_FILE.test(entry.name) ? 'editor' : 'preview');
    setSelected(entry);
  };

  const remove = async (entry: FileEntry) => {
    if (!devMode() || blocked() || !window.confirm(tf('fileDeleteConfirm', { path: entry.path })))
      return;
    clear();
    setBusy(true);
    try {
      try {
        await deletePath(entry.path);
      } catch (err) {
        if (!entry.is_dir || !(err as Error).message.includes('directory_not_empty')) throw err;
        if (!window.confirm(tf('fileDeleteDirNotEmpty', { path: entry.path }))) return;
        await deletePath(entry.path, { recursive: true });
      }
      pushToast(t('fileDeleteComplete'), 'success');
      await dirs.reload();
    } catch (err) {
      pushToast((err as Error).message, 'error');
    } finally {
      setBusy(false);
    }
  };

  const startDownload = async (entry: FileEntry) => {
    if (download() || busy()) return;
    clear();
    const controller = new AbortController();
    const label = `${t('fileDownloadingFolder')} ${entry.path}`;
    // The native progress element requires a finite value on its first render.
    setTransfer({ label, percent: 0 });
    setDownload(controller);
    try {
      const blob = await downloadFolderTar(
        entry.path,
        (done, total) => {
          setTransfer({ label, percent: Math.round((done / total) * 100) });
        },
        controller.signal,
      );
      const link = document.createElement('a');
      link.href = URL.createObjectURL(blob);
      link.download = entry.name + '.tar';
      link.click();
      URL.revokeObjectURL(link.href);
      pushToast(t('fileDownloadFolderDone'), 'success');
    } catch (err) {
      if (controller.signal.aborted) pushToast(t('fileDownloadFolderCancelled'), 'info');
      else pushToast((err as Error).message || t('fileDownloadFolderFailed'), 'error');
    } finally {
      setDownload(undefined);
      setTransfer(undefined);
    }
  };

  const choose = (input: HTMLInputElement) => {
    const files = Array.from(input.files ?? []);
    input.value = '';
    if (!files[0]) return;
    try {
      const folder = input === folderInput;
      setItems(folder ? folderItems(files) : [{ file: files[0], relativePath: files[0].name }]);
      setTarget(joinPath(dirs.path(), files[0].name));
      setAction(folder ? 'fileUploadFolder' : 'fileUpload');
    } catch (err) {
      pushToast((err as Error).message, 'error');
    }
  };
  const totalBytes = createMemo(() => items().reduce((sum, item) => sum + item.file.size, 0));
  const cancelWrite = () => {
    setAction(undefined);
    setItems([]);
    setWriteError('');
  };
  const write = async () => {
    const kind = action();
    if (!kind || !devMode() || busy() || download()) return;
    const name = target().trim();
    const base = dirs.path();
    const folder = kind === 'fileUploadFolder';
    if (
      kind === 'fileCreateFolder' &&
      (!name || /[\\/]/.test(name) || name === '.' || name.includes('..'))
    ) {
      return setWriteError(t('fileFolderNameRequired'));
    }
    if (kind === 'fileUpload' && (!name.startsWith('/') || name.endsWith('/')))
      return setWriteError(t('fileSelectAndPath'));
    let activePath = base;
    let completed = 0;
    let bytes = 0;
    const total = items().length;
    const size = totalBytes();
    setWriteError('');
    setBusy(true);
    clear();
    try {
      if (kind === 'fileCreateFolder') {
        await createFolder(joinPath(base, name));
      } else {
        if (folder) {
          // Create parents before their children, including nested empty ancestors.
          const parents = new Set(
            items().map((item) => parentOf(joinPath(base, item.relativePath))),
          );
          for (const dir of [...parents].sort()) {
            activePath = dir;
            await createFolder(dir, { recursive: true });
          }
        }
        for (const { file, relativePath } of items()) {
          activePath = folder ? joinPath(base, relativePath) : name;
          const progress = (loaded: number) =>
            setTransfer({
              label: folder
                ? tf('fileFolderUploading', { completed, total, path: relativePath })
                : tf('fileUploading', {
                    path: name,
                    loaded: formatBytes(loaded),
                    total: formatBytes(size),
                  }),
              percent: Math.round(100 * (size ? (bytes + loaded) / size : completed / total)),
            });
          progress(0);
          await uploadFile(activePath, file, progress);
          bytes += file.size;
          completed++;
        }
      }
      cancelWrite();
      pushToast(
        t(
          folder
            ? 'fileFolderUploadComplete'
            : kind === 'fileUpload'
              ? 'fileUploadComplete'
              : 'fileFolderCreated',
        ),
        'success',
      );
    } catch (err) {
      const error = (err as Error).message;
      const message = folder
        ? tf('fileFolderUploadFailed', { path: activePath, completed, total, error })
        : error;
      setWriteError(message);
    } finally {
      setTransfer(undefined);
      await dirs.reload(kind === 'fileUpload' ? parentOf(name) : base);
      setBusy(false);
    }
  };

  const tree = () => <FileTree dirs={dirs} navigate={navigate} />;
  const toggleDev = () => {
    if (devMode() || window.confirm(t('fileDevModeConfirm'))) setDevMode(!devMode());
  };
  const blocked = () => busy() || !!download() || !!dirs.pending();
  return (
    <section
      class={['files', { 'file-writable': devMode() }]}
      onKeyDown={(event) => {
        if (event.key === 'Escape' && view() === 'preview' && !action()) clear();
      }}
    >
      <header class="file-bar">
        <h2 class="page-header-title">{t('navFiles')}</h2>
        <button class="compact-only" aria-label={t('fileTree')} onClick={() => setTreeOpen(true)}>
          <Folder size={19} />
        </button>
        <button
          class="shell-icon"
          aria-label={t('fileUpDir')}
          title={t('fileUpDir')}
          disabled={dirs.path() === '/' || busy()}
          onClick={() => navigate(parentOf(dirs.path()))}
        >
          <ArrowUp size={18} />
        </button>
        <button
          class="shell-icon"
          aria-label={t('fileRefresh')}
          title={t('fileRefresh')}
          disabled={!!dirs.pending() || refreshing() || busy()}
          onClick={refresh}
        >
          <RefreshCw size={16} />
        </button>
        <nav class="file-path" ref={crumbs}>
          <button onClick={() => navigate('/')}>{t('fileRoot')}</button>
          <For each={parts()}>
            {(part, index) => (
              <button
                onClick={() =>
                  navigate(
                    '/' +
                      parts()
                        .slice(0, index() + 1)
                        .join('/'),
                  )
                }
              >
                {part}
              </button>
            )}
          </For>
        </nav>
        <button
          class="file-dev"
          role="switch"
          aria-checked={devMode() ? 'true' : 'false'}
          disabled={busy()}
          onClick={toggleDev}
        >
          {t('fileDevMode')}
        </button>
      </header>
      <Show
        when={!compact()}
        fallback={
          <Modal open={treeOpen()} title={t('fileTree')} onClose={() => setTreeOpen(false)}>
            {tree()}
          </Modal>
        }
      >
        <aside>
          <h3>{t('fileTree')}</h3>
          {tree()}
        </aside>
      </Show>
      <div class="file-main">
        <div class="file-bar file-tools">
          <Show when={devMode()}>
            <button
              disabled={blocked()}
              onClick={() => {
                setTarget('');
                setAction('fileCreateFolder');
              }}
            >
              <Plus size={17} />
              {t('fileCreateFolder')}
            </button>
            <button disabled={blocked()} onClick={() => fileInput.click()}>
              <Upload size={16} />
              {t('fileChoose')}
            </button>
            <button disabled={blocked()} onClick={() => folderInput.click()}>
              <Folder size={17} />
              {t('fileUploadFolder')}
            </button>
            <input
              type="file"
              hidden
              ref={fileInput}
              onChange={(event) => choose(event.currentTarget)}
            />
            <input
              type="file"
              hidden
              multiple
              ref={(element) => {
                folderInput = element;
                element.webkitdirectory = true;
              }}
              onChange={(event) => choose(event.currentTarget)}
            />
          </Show>
          <label>
            <Search size={16} />
            <input
              type="search"
              aria-label={t('fileFilter')}
              placeholder={t('fileFilter')}
              value={query()}
              onInput={(event) => {
                clear();
                setQuery(event.currentTarget.value);
              }}
            />
          </label>
        </div>
        <div class="file-columns">
          <button onClick={() => sort(false)}>
            {t('fileColName')}
            <Show when={!bySize()}>
              <ChevronDown size={14} class={descending() ? '' : 'rotate-180'} />
            </Show>
          </button>
          <span class="desktop-only">{t('fileColType')}</span>
          <button class="justify-end" onClick={() => sort(true)}>
            {t('fileColSize')}
            <Show when={bySize()}>
              <ChevronDown size={14} class={descending() ? '' : 'rotate-180'} />
            </Show>
          </button>
        </div>
        <div
          class="file-list"
          ref={list}
          onClick={(event) => {
            if (event.target === list) clear();
          }}
        >
          <For
            each={visible()}
            fallback={
              <p class="p-5 text-center text-sm">
                {dirs.pending() ? (
                  t('statusLoading')
                ) : !entries() ? (
                  <button onClick={refresh}>{t('fileRefresh')}</button>
                ) : query() ? (
                  t('fileNoMatches')
                ) : (
                  t('fileEmpty')
                )}
              </p>
            }
          >
            {(entry) => (
              <div class={['file-row', { 'file-active': selected() === entry }]}>
                <button
                  class="file-entry-name"
                  title={entry.name}
                  onClick={() => select(entry)}
                  onDblClick={() => {
                    if (!entry.is_dir && TEXT_FILE.test(entry.name) && view() === 'preview')
                      setView('editor');
                  }}
                >
                  <span class="flex min-w-0 items-center gap-3">
                    <Show
                      when={entry.is_dir}
                      fallback={<FileText size={21} data-type={fileType(entry)} />}
                    >
                      <Folder class="file-folder" size={22} />
                    </Show>
                    <span class="truncate">{entry.name}</span>
                  </span>
                  <span class="desktop-only">{fileType(entry)}</span>
                  <span class="text-right">{entry.is_dir ? '—' : formatBytes(entry.size)}</span>
                </button>
                <Show
                  when={entry.is_dir}
                  fallback={
                    <a
                      class="shell-icon"
                      href={fileUrl(entry.path)}
                      download={entry.name}
                      title={t('fileDownload')}
                      aria-label={`${t('fileDownload')}: ${entry.name}`}
                    >
                      <HardDriveDownload size={18} />
                    </a>
                  }
                >
                  <button
                    class="shell-icon"
                    title={t('fileDownloadFolder')}
                    aria-label={`${t('fileDownloadFolder')}: ${entry.name}`}
                    disabled={blocked()}
                    onClick={() => startDownload(entry)}
                  >
                    <HardDriveDownload size={18} />
                  </button>
                </Show>
                <Show when={devMode()}>
                  <button
                    class="shell-icon file-delete"
                    title={t('fileDelete')}
                    aria-label={`${t('fileDelete')}: ${entry.name}`}
                    disabled={blocked()}
                    onClick={() => remove(entry)}
                  >
                    <Trash2 size={17} />
                  </button>
                </Show>
              </div>
            )}
          </For>
        </div>
        <footer class="file-bar">
          <span>{tf('fileCount', { count: visible().length })}</span>
          <Show when={dirs.pending()}>{t('statusLoading')}</Show>
          <Show when={disk()}>
            {(info) => {
              const used = () => usedPercent(info().total_bytes, info().free_bytes);
              return (
                <Show when={info().total_bytes > 0}>
                  <span
                    class="file-disk"
                    title={`${t('sysInfoDiskFree')}: ${formatBytes(info().free_bytes)}`}
                  >
                    <span class="file-meter" aria-hidden="true">
                      <span style={{ width: `${used()}%`, 'min-width': used() ? '1px' : '0' }} />
                    </span>
                    {t('sysInfoDiskUsed')} {formatBytes(info().total_bytes - info().free_bytes)} /{' '}
                    {formatBytes(info().total_bytes)} ·{' '}
                    {used() && used() < 1 ? '<1' : Math.round(used())}%
                  </span>
                </Show>
              );
            }}
          </Show>
        </footer>
        <Show when={selected()} keyed>
          {(entry) => (
            <FilePreview
              entry={entry}
              view={view()}
              setView={setView}
              writable={devMode() && !busy() && !download()}
              close={clear}
              saved={() => dirs.reload()}
            />
          )}
        </Show>
        <Show when={download()}>
          {(controller) => (
            <div class="file-bar">
              <span class="truncate">{transfer()?.label}</span>
              <progress max="100" value={transfer()?.percent ?? 0} />
              <button onClick={() => controller().abort()}>{t('fileDownloadFolderCancel')}</button>
            </div>
          )}
        </Show>
      </div>
      <Modal
        open={!!action()}
        title={action() && t(action()!)}
        subtitle={dirs.path()}
        widthClass="max-w-md"
        onClose={() => {
          if (!busy()) cancelWrite();
        }}
        actions={
          <Button size="sm" variant="primary" disabled={busy()} onClick={write}>
            {action() === 'fileCreateFolder' ? t('fileCreateFolder') : t('fileUpload')}
          </Button>
        }
      >
        <div class="page-section break-all">
          <Show when={writeError()}>
            <p class="text-danger text-sm" role="alert">
              {writeError()}
            </p>
          </Show>
          <Show when={items()[0]}>
            {(item) => (
              <p class="mb-2 text-sm">
                {action() === 'fileUploadFolder'
                  ? tf('fileFolderSelectionSummary', {
                      name: item().relativePath.split('/')[0]!,
                      count: items().length,
                      size: formatBytes(totalBytes()),
                    })
                  : `${item().file.name} · ${formatBytes(totalBytes())}`}
              </p>
            )}
          </Show>
          <Show when={action() !== 'fileUploadFolder'}>
            <input
              value={target()}
              disabled={busy()}
              placeholder={t(action() === 'fileCreateFolder' ? 'fileNewFolder' : 'fileUploadPath')}
              onInput={(event) => setTarget(event.currentTarget.value)}
              onKeyDown={(event) => {
                if (event.key === 'Enter' && !event.isComposing) void write();
              }}
            />
          </Show>
          <Show when={transfer()}>
            {(progress) => (
              <div role="status" class="mt-2 text-sm">
                {progress().label} · {progress().percent}%
                <progress class="block w-full" max="100" value={progress().percent} />
              </div>
            )}
          </Show>
        </div>
      </Modal>
    </section>
  );
}
