import { For, Show, type Component } from 'solid-js';
import { LoaderCircle, MoreHorizontal, PanelLeft, Plus } from '../ui/icons';
import { t } from '../../i18n';
import type { WebImSession } from '../../api/client';
import type { createWebChat } from '../../state/webim';
import { Button } from '../ui/Button';
import { PopupMenu } from '../ui/PopupMenu';

type SessionListProps = {
  chat: ReturnType<typeof createWebChat>;
  menu: string;
  onMenu: (id: string) => void;
  onSelect: (id: string) => void;
  onNew: () => void;
  onClose: () => void;
  onDialog: (kind: 'rename' | 'delete', session: WebImSession) => void;
  onError: (message: string) => void;
};
export const sessionLabel = (session?: WebImSession) =>
  session?.title ||
  (session?.source && session.source !== 'web'
    ? `${session.source} · ${session.alias}`
    : t('chatNew'));
export const sourceLabel = (source: string) =>
  ({
    web: 'Web',
    wechat: t('imWechatTitle'),
    telegram: t('imTelegramTitle'),
    feishu: t('imFeishuTitle'),
    qq: t('imQqTitle'),
  })[source] ?? source;

export const SessionList: Component<SessionListProps> = (props) => (
  <aside class="chat-sessions" aria-label={t('chatSessions')}>
    <div class="chat-sessions-heading desktop-only">
      <Button class="flex-1 justify-start" variant="ghost" onClick={props.onNew}>
        <Plus size={18} />
        {t('chatNew')}
      </Button>
      <Button variant="ghost" size="xs" aria-label={t('closeDialog')} onClick={props.onClose}>
        <PanelLeft size={18} />
      </Button>
    </div>
    <div class="chat-source-filter">
      <select
        aria-label={t('chatAll')}
        value={props.chat.source()}
        onChange={(event) =>
          void props.chat
            .filter(event.currentTarget.value)
            .catch((error) => props.onError(error.message))
        }
      >
        <option value="all">{t('chatAll')}</option>
        <For
          each={[
            ...new Set([
              'web',
              'wechat',
              'telegram',
              'feishu',
              'qq',
              ...props.chat.sessions().map((session) => session.source),
            ]),
          ]}
        >
          {(source) => <option value={source}>{sourceLabel(source)}</option>}
        </For>
      </select>
    </div>
    <nav class="chat-session-items" aria-label={t('chatSessions')}>
      <Show when={!props.chat.sessions().length}>
        <p class="px-3 text-sm text-[var(--color-text-muted)]">{t('chatEmptyList')}</p>
      </Show>
      <For
        each={props.chat
          .sessions()
          .filter(
            (session) => props.chat.source() === 'all' || session.source === props.chat.source(),
          )}
      >
        {(session) => (
          <div class={`chat-session ${props.chat.active() === session.session ? 'is-active' : ''}`}>
            <button
              class="chat-session-select"
              onClick={() => props.onSelect(session.session)}
              aria-current={props.chat.active() === session.session ? 'page' : undefined}
            >
              <span class="truncate">{sessionLabel(session)}</span>
              <span class="chat-session-source">
                {sourceLabel(session.source)}
                <Show
                  when={(props.chat.threads[session.session]?.run ?? session.run_state) !== 'idle'}
                >
                  <LoaderCircle size={12} class="animate-spin" />
                </Show>
              </span>
            </button>
            <PopupMenu
              open={props.menu === session.session}
              onOpenChange={(open) =>
                props.onMenu(open ? session.session : props.menu === session.session ? '' : props.menu)
              }
              label={t('chatActions')}
              triggerClass="shell-icon"
              trigger={<MoreHorizontal size={19} />}
            >
              {(close) => (
                <>
                  <button
                    type="button"
                    role="menuitem"
                    tabindex={-1}
                    class="shell-menu-item"
                    onClick={() => {
                      close();
                      props.onDialog('rename', session);
                    }}
                  >
                    {t('chatRename')}
                  </button>
                  <button
                    type="button"
                    role="menuitem"
                    tabindex={-1}
                    class="shell-menu-item text-red-400"
                    onClick={() => {
                      close();
                      props.onDialog('delete', session);
                    }}
                  >
                    {t('chatDelete')}
                  </button>
                </>
              )}
            </PopupMenu>
          </div>
        )}
      </For>
      <Show when={props.chat.more()}>
        <Button
          variant="ghost"
          class="w-full"
          onClick={() => void props.chat.loadMore().catch((error) => props.onError(error.message))}
        >
          {t('chatMore')}
        </Button>
      </Show>
    </nav>
  </aside>
);
