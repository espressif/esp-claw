import { Key } from '@solid-primitives/keyed';
import { ExecutionTurn } from '../components/webim/ExecutionTurn';
import { Show, createEffect, createSignal, onSettled, type Component } from 'solid-js';
import {
  ArrowLeft,
  ChevronDown,
  LoaderCircle,
  MessageSquare,
  MessagesSquare,
  PanelLeft,
  SquarePen,
} from '../components/ui/icons';
import { createFolder, uploadFile, type WebImApproval, type WebImSession } from '../api/client';
import { createWebChat } from '../state/webim';
import { t } from '../i18n';
import { createCompactLayout, createMobilePanel } from '../state/responsive';
import { useShell } from '../components/layout/ShellContext';
import { ChatComposer } from '../components/webim/ChatComposer';
import { SessionList, sessionLabel, sourceLabel } from '../components/webim/SessionList';
import { Button } from '../components/ui/Button';
import { Modal } from '../components/ui/Modal';
import { MarkdownMessage, loadMarkdownRuntime } from '../components/webim/MarkdownMessage';

function operationDetails(op: WebImApproval): string {
  try {
    const args = JSON.parse(op.arguments);
    if (op.api === 'app.remove' && typeof args.app_id === 'string') return args.app_id;
    if (op.api === 'storage.format_data' && args.restart === true && typeof args.data_root === 'string') return args.data_root;
    if (op.api === 'system.restart' && typeof args.delay_ms === 'number' && typeof args.reason === 'string') {
      return [args.delay_ms + ' ms', args.reason].filter(Boolean).join(' · ');
    }
  } catch {
    // Preserve the original arguments for unknown payloads.
  }
  return op.arguments;
}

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
  const [readingProcess, setReadingProcess] = createSignal(false);
  let renderedLiveSize = 0,
    nearBottom = true;
  let messagesEl: HTMLDivElement | undefined,
    inputEl: HTMLTextAreaElement | undefined,
    fileEl: HTMLInputElement | undefined;
  let renderedSession = '',
    renderedCount = 0,
    renderedRevision = 0;
  const label = sessionLabel;
  const repliesToSource = () =>
    !!chat.session()?.reply_channel && chat.session()!.reply_channel !== 'web';
  const pending = () => chat.thread().pending;
  const running = () => !chat.thread().approval && chat.thread().run !== 'idle';
  const canSend = () =>
    chat.online() &&
    (!chat.active() || !!chat.session()?.can_send) &&
    !uploading() &&
    !running() && !chat.thread().replying &&
    pending()?.state !== 'sending';
  const bottom = () => {
    setReadingProcess(false);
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
  createEffect(
    () => !compact() && sessions.open(),
    (shouldClose) => {
      if (shouldClose) sessions.close();
    },
  );
  onSettled(() => {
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
    return () => shell?.setHeader(undefined);
  });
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
  onSettled(() => {
    void chat.start();
    void loadMarkdownRuntime()
      .then(() => setMarkdown(true))
      .catch(() => {
        /* Plain text remains available offline. */
      });
  });
  createEffect(
    () => {
      const current = chat.thread();
      return {
        id: chat.active(),
        revision: chat.noticeRevision(),
        count:
          current.messages.length +
          current.notices.length +
          (chat.pendingMessage() ? 1 : 0) +
          (current.approval ? 1 : 0),
        liveSize: current.turns.reduce(
          (sum, turn) =>
            sum +
            turn.items.reduce((n, item) => n + (item.type === 'text' ? item.text.length : 1), 0),
          0,
        ),
      };
    },
    ({ id, revision, count, liveSize }) => {
      const switched = renderedSession !== id;
      const savedScroll = chat.thread().scroll;
      const added =
        count > renderedCount || liveSize > renderedLiveSize || revision !== renderedRevision;
      renderedSession = id;
      renderedCount = count;
      renderedRevision = revision;
      renderedLiveSize = liveSize;
      requestAnimationFrame(() => {
        if (!messagesEl || chat.active() !== id || (compact() && sessions.open())) return;
        if (switched) {
          setReadingProcess(false);
          messagesEl.scrollTop = savedScroll < 0 ? messagesEl.scrollHeight : savedScroll;
          setNewMessages(false);
        } else if (added && nearBottom && !readingProcess()) bottom();
        else if (added) setNewMessages(true);
      });
    },
  );
  let listWasOpen = false;
  createEffect(
    () => compact() && sessions.open(),
    (open) => {
      if (listWasOpen && !open) {
        requestAnimationFrame(() => {
          if (messagesEl) {
            const saved = chat.thread().scroll;
            messagesEl.scrollTop = saved < 0 ? messagesEl.scrollHeight : saved;
          }
        });
      }
      listWasOpen = open;
    },
  );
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
            if (messagesEl && !(compact() && sessions.open())) {
              nearBottom =
                messagesEl.scrollHeight - messagesEl.clientHeight - messagesEl.scrollTop < 180;
              chat.scroll(messagesEl.scrollTop);
            }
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
            <Show when={chat.noticeRevision() >= 0 && !chat.thread().loading && !chat.thread().messages.length && !chat.thread().notices.length && !pending()}>
              <div class="my-auto flex flex-col items-center gap-3 py-16 text-center">
                <MessageSquare size={28} class="text-[var(--color-text-muted)]" />
                <h3 class="m-0 text-xl font-medium">{t('chatWelcome')}</h3>
                <p class="m-0 text-sm text-[var(--color-text-muted)]">{t('chatWelcomeHint')}</p>
              </div>
            </Show>
            <Key each={chat.rows()} by="key">
              {(row) => (
                <>
                  <Show when={row().message}>
                    {(message) => (
                      <article
                        class={`chat-message ${message().role === 'user' ? 'chat-message-user' : 'chat-message-assistant'}`}
                        data-role={message().role}
                      >
                        <MarkdownMessage preview={markdown()} text={message().text} />
                      </article>
                    )}
                  </Show>
                  <Show when={row().notice}>
                    {(notice) => (
                      <article class="chat-message chat-message-assistant" data-role="notice">
                        <MarkdownMessage preview={markdown()} text={notice().text} />
                      </article>
                    )}
                  </Show>
                  <Show when={row().pending}>
                    {(message) => (
                      <article class="chat-message chat-message-user" data-role="user">
                        <MarkdownMessage preview={markdown()} text={chat.pendingText(message())} />
                        <div
                          class="mt-1 flex items-center gap-2 text-xs text-[var(--color-text-muted)]"
                          role="status"
                        >
                          <span>
                            {message().state === 'sending'
                              ? t('chatSending')
                              : message().state === 'accepted'
                                ? t('chatAccepted')
                                : t('chatUnknown')}
                          </span>
                          <Show when={message().state === 'failed'}>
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
                      </article>
                    )}
                  </Show>
                  <Show when={row().turn}>
                    {(turn) => (
                      <ExecutionTurn
                        turn={turn()}
                        markdown={markdown()}
                        toggle={() => chat.toggleTurn(turn().id)}
                        interact={() => {
                          setReadingProcess(true);
                          chat.inspectTurn(turn().id);
                        }}
                        toggleTool={(iteration, toolId, open) =>
                          chat.toggleTool(turn().id, iteration, toolId, open)
                        }
                      />
                    )}
                  </Show>
                </>
              )}
            </Key>
            <Show when={chat.thread().approval}>
              {(op) => (
                <article class="chat-message chat-message-assistant whitespace-pre-wrap break-all" data-role="approval" role="status">
                  <strong>{op().api === 'storage.format_data' ? t('chatFormatData') : op().api === 'system.restart' ? t('chatRestart') : op().api === 'app.remove' ? t('chatRemoveApp') : op().api}</strong>
                  <div>{operationDetails(op())}</div>
                  <div>{t('chatApprovalHint').replace('{code}', String(op().code))}</div>
                </article>
              )}
            </Show>
            <Show when={repliesToSource() && chat.thread().delivery === 'failed'}>
              <p role="alert" class="text-xs text-amber-400">
                {t('chatDeliveryFailed')}
              </p>
            </Show>
            <Show when={running() && !chat.thread().turns.some((turn) => turn.state === 'running')}>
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
          running={running()}
          stopping={chat.thread().stopping}
          canStop={chat.online()}
          onStop={() => void chat.stop()}
          uploading={uploading()}
          awaitingApproval={!!chat.thread().approval}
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
