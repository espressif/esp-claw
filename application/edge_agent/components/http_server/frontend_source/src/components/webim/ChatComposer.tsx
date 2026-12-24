import { For, Show, createEffect, onSettled, type Component } from 'solid-js';
import { ArrowUp, ImagePlus, LoaderCircle, Square, X } from '../ui/icons';
import { t } from '../../i18n';
import { createCompactLayout } from '../../state/responsive';

type ComposerProps = {
  value: string;
  files: string[];
  canSend: boolean;
  uploading: boolean;
  awaitingApproval: boolean;
  running: boolean;
  stopping: boolean;
  canStop: boolean;
  onStop: () => void;
  onDraft: (value: string) => void;
  onSend: () => void;
  onAttach: () => void;
  onRemove: (path: string) => void;
  inputRef: (input: HTMLTextAreaElement) => void;
};

export const ChatComposer: Component<ComposerProps> = (props) => {
  const compact = createCompactLayout();
  let input!: HTMLTextAreaElement;
  let frame = 0;
  const resize = () => {
    input.style.height = '0px';
    input.style.height = `${Math.min(input.scrollHeight, Math.max(44, Math.min(144, (window.visualViewport?.height ?? window.innerHeight) * 0.3)))}px`;
  };
  createEffect(
    () => props.value,
    () => {
      cancelAnimationFrame(frame);
      frame = requestAnimationFrame(resize);
      return () => cancelAnimationFrame(frame);
    },
  );
  onSettled(() => {
    const update = () => {
      cancelAnimationFrame(frame);
      frame = requestAnimationFrame(resize);
    };
    window.addEventListener('resize', update);
    window.visualViewport?.addEventListener('resize', update);
    return () => {
      cancelAnimationFrame(frame);
      window.removeEventListener('resize', update);
      window.visualViewport?.removeEventListener('resize', update);
    };
  });
  return (
    <div class="chat-compose-area">
      <Show when={props.files.length}>
        <div class="chat-attachments">
          <For each={props.files}>
            {(path) => (
              <span class="chat-attachment">
                <span>{path.split('/').pop()}</span>
                <button
                  type="button"
                  class="shell-icon"
                  aria-label={t('chatAttachRemove')}
                  onClick={() => props.onRemove(path)}
                >
                  <X size={15} />
                </button>
              </span>
            )}
          </For>
        </div>
      </Show>
      <div class="chat-composer">
        <button
          type="button"
          class="shell-icon"
          aria-label={t('webimAttach')}
          disabled={props.awaitingApproval || props.uploading || props.files.length >= 4}
          onClick={props.onAttach}
        >
          <Show when={props.uploading} fallback={<ImagePlus size={21} />}>
            <LoaderCircle size={21} class="animate-spin" />
          </Show>
        </button>
        <textarea
          ref={(element) => {
            input = element;
            props.inputRef(element);
          }}
          rows={1}
          class="chat-input"
          aria-label={t('webimPlaceholder')}
          placeholder={t('webimPlaceholder')}
          value={props.value}
          onInput={(event) => {
            props.onDraft(event.currentTarget.value);
            resize();
          }}
          onKeyDown={(event) => {
            if (event.key !== 'Enter' || event.shiftKey || event.isComposing) return;
            if (compact() && !event.ctrlKey && !event.metaKey) return;
            event.preventDefault();
            if (props.canSend && (props.value.trim() || props.files.length)) props.onSend();
          }}
        />
        <button
          type="button"
          class="chat-send shell-icon"
          aria-label={
            props.running ? (props.stopping ? t('chatStopping') : t('chatStop')) : t('webimSend')
          }
          disabled={
            props.running
              ? !props.canStop || props.stopping
              : !props.canSend || (!props.value.trim() && !props.files.length)
          }
          onClick={() => {
            if (props.running) props.onStop();
            else props.onSend();
          }}
        >
          <Show when={props.running} fallback={<ArrowUp size={22} />}>
            <Show when={props.stopping} fallback={<Square size={18} fill="currentColor" />}>
              <LoaderCircle size={22} class="animate-spin" />
            </Show>
          </Show>
        </button>
      </div>
    </div>
  );
};
