import {
  For,
  Show,
  createEffect,
  createSignal,
  onMount,
  onCleanup,
  type Component,
} from 'solid-js';
import {
  ArrowLeft,
  ChevronDown,
  LoaderCircle,
  MessageSquare,
  MessagesSquare,
  PanelLeft,
  SquarePen,
} from 'lucide-solid';
import { createFolder, uploadFile, type WebImSession } from '../api/client';
import { createWebChat } from '../state/webim';
import { t } from '../i18n';
import { createCompactLayout, createMobilePanel } from '../state/responsive';
import { useShell } from '../components/layout/ShellContext';
import { ChatComposer } from '../components/webim/ChatComposer';
import { SessionList, sessionLabel, sourceLabel } from '../components/webim/SessionList';
import { Button } from '../components/ui/Button';
import { Modal } from '../components/ui/Modal';
import { MarkdownMessage, loadMarkdownRuntime } from '../components/webim/MarkdownMessage';

export const WebImPage: Component = () => {
  const chat = createWebChat();
  const compact = createCompactLayout();
  const sessions = createMobilePanel();
  const shell = useShell();
  const [sidebar, setSidebar] = createSignal(true);
  const [markdown, setMarkdown] = createSignal(false);
  const [menu, setMenu] = createSignal('');
  const [dialog, setDialog] = createSignal<{ kind: 'rename' | 'delete'; session: WebImSession }>();
  const [title, setTitle] = createSignal('');
  const [actionError, setActionError] = createSignal('');
  const [saving, setSaving] = createSignal(false);
  const [uploading, setUploading] = createSignal(false);
  const [newMessages, setNewMessages] = createSignal(false);
  let messagesEl: HTMLDivElement | undefined,
    inputEl: HTMLTextAreaElement | undefined,
    fileEl: HTMLInputElement | undefined;
  let renderedSession = '',
    renderedCount = 0;
  const label = sessionLabel;
  const repliesToSource = () =>
    !!chat.session()?.reply_channel && chat.session()!.reply_channel !== 'web';
  const pending = () => chat.thread().pending;
  const running = () => chat.thread().run !== 'idle';
  const canSend = () =>
    chat.online() &&
    (!chat.active() || !!chat.session()?.can_send) &&
    !uploading() &&
    !running() &&
    pending()?.state !== 'sending';
  const bottom = () => {
    if (messagesEl) {
      messagesEl.scrollTop = messagesEl.scrollHeight;
      chat.scroll(messagesEl.scrollTop);
    }
    setNewMessages(false);
  };
  const select = (id: string) => {
    setMenu('');
    setNewMessages(false);
    if (compact()) sessions.close(() => void chat.select(id));
    else void chat.select(id);
  };
  const fresh = () => {
    const change = () => {
      chat.fresh();
      setMenu('');
      inputEl?.focus({ preventScroll: true });
    };
    if (compact()) sessions.close(change);
    else change();
  };
  const openSessions = () => {
    inputEl?.blur();
    setMenu('');
    sessions.show();
  };
  createEffect(() => {
    if (!compact() && sessions.open()) sessions.close();
  });
  shell?.setHeader({
    get title() {
      return sessions.open() ? t('chatSessions') : label(chat.session());
    },
    get leading() {
      return sessions.open() ? (
        <button
          class="shell-icon compact-only"
          aria-label={t('chatBack')}
          onClick={() => sessions.close()}
        >
          <ArrowLeft size={21} />
        </button>
      ) : undefined;
    },
    get actions() {
      return (
        <Show when={compact()}>
          <Show when={!sessions.open()}>
            <button class="shell-icon" aria-label={t('chatSessions')} onClick={openSessions}>
              <MessagesSquare size={20} />
            </button>
          </Show>
          <button class="shell-icon" aria-label={t('chatNew')} onClick={fresh}>
            <SquarePen size={20} />
          </button>
        </Show>
      );
    },
  });
  onCleanup(() => shell?.setHeader(undefined));
  const openDialog = (kind: 'rename' | 'delete', session: WebImSession) => {
    setDialog({ kind, session });
    setTitle(label(session));
    setMenu('');
    setActionError('');
  };
  const commit = async () => {
    const current = dialog();
    if (!current || saving()) return;
    setSaving(true);
    setActionError('');
    try {
      if (current.kind === 'rename') await chat.rename(current.session.session, title().trim());
      else await chat.remove(current.session.session);
      setDialog(undefined);
    } catch (e) {
      setActionError((e as Error).message);
    } finally {
      setSaving(false);
    }
  };
  const upload = async (event: Event) => {
    const target = event.currentTarget as HTMLInputElement,
      file = target.files?.[0];
    if (!file) return;
    const id = chat.active();
    const path = `/inbox/webim/${Date.now().toString(36)}_${file.name.replace(/[^a-zA-Z0-9._-]/g, '_')}`;
    setUploading(true);
    setActionError('');
    try {
      await createFolder('/inbox/webim');
      await uploadFile(path, file);
      chat.files(id, [...(chat.threads[id]?.files ?? []), path]);
    } catch (e) {
      setActionError((e as Error).message);
    } finally {
      setUploading(false);
      target.value = '';
    }
  };
  onMount(() => {
    void chat.start();
    void loadMarkdownRuntime()
      .then(() => setMarkdown(true))
      .catch(() => {
        /* Plain text remains available offline. */
      });
  });
  createEffect(() => {
    const id = chat.active(),
      count = chat.thread().messages.length,
      savedScroll = chat.thread().scroll;
    const switched = renderedSession !== id;
    const added = count > renderedCount;
    renderedSession = id;
    renderedCount = count;
    requestAnimationFrame(() => {
      if (!messagesEl || (compact() && sessions.open())) return;
      if (switched) {
        messagesEl.scrollTop = savedScroll < 0 ? messagesEl.scrollHeight : savedScroll;
        setNewMessages(false);
      } else if (
        added &&
        (savedScroll < 0 || messagesEl.scrollHeight - messagesEl.clientHeight - savedScroll < 180)
      )
        bottom();
      else if (added) setNewMessages(true);
    });
  });
  let listWasOpen = false;
  createEffect(() => {
    const open = compact() && sessions.open();
    if (listWasOpen && !open)
      requestAnimationFrame(() => {
        if (messagesEl) {
          const saved = chat.thread().scroll;
          messagesEl.scrollTop = saved < 0 ? messagesEl.scrollHeight : saved;
        }
      });
    listWasOpen = open;
  });
  const older = async () => {
    if (!messagesEl) return;
    const id = chat.active(),
      height = messagesEl.scrollHeight,
      top = messagesEl.scrollTop;
    await chat.load(id, true);
    requestAnimationFrame(() => {
      if (messagesEl && chat.active() === id) {
        messagesEl.scrollTop = top + messagesEl.scrollHeight - height;
        chat.scroll(messagesEl.scrollTop);
      }
    });
  };

  return (
    <div class="web-chat">
      <Show when={compact() ? sessions.open() : sidebar()}>
        <SessionList
          chat={chat}
          menu={menu()}
          onMenu={setMenu}
          onSelect={select}
          onNew={fresh}
          onClose={() => {
            if (compact()) sessions.close();
            else setSidebar(false);
          }}
          onDialog={openDialog}
          onError={setActionError}
        />
      </Show>
      <main class="chat-conversation" hidden={compact() && sessions.open()}>
        <header class="chat-desktop-heading desktop-only">
          <Show when={!sidebar()}>
            <Button
              variant="ghost"
              size="xs"
              aria-label={t('chatSessions')}
              onClick={() => setSidebar(true)}
            >
              <PanelLeft size={18} />
            </Button>
          </Show>
          <h2 class="m-0 min-w-0 flex-1 truncate text-sm font-medium">{label(chat.session())}</h2>
          <Show when={!chat.online()}>
            <span class="text-xs text-amber-400">{t('chatDisconnected')}</span>
          </Show>
        </header>
        <div
          ref={messagesEl}
          class="chat-messages"
          onScroll={() => {
            if (messagesEl && !(compact() && sessions.open())) chat.scroll(messagesEl.scrollTop);
          }}
        >
          <div class="chat-message-column">
            <Show when={chat.thread().more}>
              <Button
                variant="ghost"
                size="sm"
                class="mx-auto"
                disabled={chat.thread().loading}
                onClick={() => void older()}
              >
                {t('chatEarlier')}
              </Button>
            </Show>
            <Show when={chat.thread().loading && !chat.thread().loaded}>
              <div class="flex items-center gap-2 text-sm text-[var(--color-text-muted)]">
                <LoaderCircle size={15} class="animate-spin" />
                {t('chatLoading')}
              </div>
            </Show>
            <Show when={!chat.thread().loading && !chat.thread().messages.length && !pending()}>
              <div class="my-auto flex flex-col items-center gap-3 py-16 text-center">
                <MessageSquare size={28} class="text-[var(--color-text-muted)]" />
                <h3 class="m-0 text-xl font-medium">{t('chatWelcome')}</h3>
                <p class="m-0 text-sm text-[var(--color-text-muted)]">{t('chatWelcomeHint')}</p>
              </div>
            </Show>
            <For each={chat.thread().messages}>
              {(message) => (
                <article
                  class={`chat-message ${message.role === 'user' ? 'chat-message-user' : 'chat-message-assistant'}`}
                  data-role={message.role}
                >
                  <MarkdownMessage preview={markdown()} text={message.text} />
                </article>
              )}
            </For>
            <Show when={pending()}>
              <div class="rounded-lg border border-[var(--color-border-subtle)] px-3 py-2 text-xs text-[var(--color-text-muted)]">
                <span>
                  {pending()?.state === 'sending'
                    ? t('chatSending')
                    : pending()?.state === 'accepted'
                      ? t('chatAccepted')
                      : t('chatUnknown')}
                </span>
                <Show when={pending()?.state === 'failed'}>
                  <Button
                    size="xs"
                    variant="ghost"
                    onClick={() => void chat.send(true)}
                    disabled={!canSend()}
                  >
                    {t('chatRetry')}
                  </Button>
                </Show>
              </div>
            </Show>
            <Show when={repliesToSource() && chat.thread().delivery === 'failed'}>
              <p role="alert" class="text-xs text-amber-400">
                {t('chatDeliveryFailed')}
              </p>
            </Show>
            <Show when={running()}>
              <div class="flex items-center gap-2 text-xs text-[var(--color-text-muted)]">
                <LoaderCircle size={14} class="animate-spin" />
                {chat.thread().run === 'queued' ? t('chatQueued') : t('chatRunning')}
              </div>
            </Show>
            <Show when={chat.thread().error || actionError() || chat.error()}>
              <div role="alert" class="rounded-lg bg-red-400/8 px-3 py-2 text-xs text-red-300">
                {chat.thread().error || actionError() || chat.error()}
                <Button variant="ghost" size="xs" onClick={() => void chat.refresh()}>
                  {t('chatRetry')}
                </Button>
              </div>
            </Show>
          </div>
        </div>
        <Show when={newMessages()}>
          <Button variant="secondary" size="sm" class="mx-auto mb-2" onClick={bottom}>
            <ChevronDown size={14} />
            {t('chatNewMessages')}
          </Button>
        </Show>
        <Show when={repliesToSource()}>
          <p class="chat-destination">
            {t('chatReplyTo')} {sourceLabel(chat.session()!.reply_channel)} ·{' '}
            {chat.session()!.chat_id}
          </p>
        </Show>
        <Show when={chat.session() && !chat.session()!.can_send}>
          <p class="chat-destination text-amber-400">{t('chatUnavailable')}</p>
        </Show>
        <input
          ref={fileEl}
          type="file"
          accept="image/*"
          class="hidden"
          onChange={(event) => void upload(event)}
        />
        <ChatComposer
          value={chat.thread().draft}
          files={chat.thread().files}
          canSend={canSend()}
          uploading={uploading()}
          onDraft={chat.draft}
          onSend={() => {
            bottom();
            void chat.send();
          }}
          onAttach={() => fileEl?.click()}
          onRemove={(path) =>
            chat.files(
              chat.active(),
              chat.thread().files.filter((file) => file !== path),
            )
          }
          inputRef={(input) => {
            inputEl = input;
          }}
        />
      </main>
      <Modal
        open={!!dialog()}
        onClose={() => {
          if (!saving()) setDialog(undefined);
        }}
        title={dialog()?.kind === 'rename' ? t('chatRename') : t('chatDelete')}
        widthClass="w-full max-w-md"
        actions={
          <>
            <Button onClick={() => setDialog(undefined)} disabled={saving()}>
              {t('chatCancel')}
            </Button>
            <Button
              variant="primary"
              disabled={saving() || (dialog()?.kind === 'rename' && !title().trim())}
              onClick={() => void commit()}
            >
              {dialog()?.kind === 'rename' ? t('chatSave') : t('chatDelete')}
            </Button>
          </>
        }
      >
        <div class="px-5 py-3">
          <Show
            when={dialog()?.kind === 'rename'}
            fallback={<p class="text-sm leading-6">{t('chatDeleteHint')}</p>}
          >
            <input
              aria-label={t('chatTitle')}
              class="w-full rounded border border-[var(--color-border-strong)] bg-transparent p-2 text-sm"
              value={title()}
              onInput={(e) => setTitle(e.currentTarget.value)}
            />
          </Show>
          <Show when={actionError()}>
            <p role="alert" class="text-xs text-red-300">
              {actionError()}
            </p>
          </Show>
        </div>
      </Modal>
    </div>
  );
};
