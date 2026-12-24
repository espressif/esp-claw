import type { JSX } from '@solidjs/web';
import { ChevronDown } from '../ui/icons';
import {
  createEffect,
  createMemo,
  createSignal,
  createUniqueId,
  For,
  onCleanup,
  Show,
} from 'solid-js';
import { fetchLlmModels, type LlmModelQuery } from '../../api/client';
import { t } from '../../i18n';
import { Button } from '../ui/Button';
import { Field } from '../ui/FormField';

type ModelFieldProps = {
  label: JSX.Element;
  placeholder?: string;
  readyMessage?: string;
  value: string;
  baseUrl: string;
  backendType: string;
  authType: string;
  apiKey: string;
  onChange: (value: string) => void;
};

export function ModelField(props: ModelFieldProps) {
  const listId = createUniqueId();
  const [open, setOpen] = createSignal(false);
  const [filtering, setFiltering] = createSignal(false);
  const [active, setActive] = createSignal(0);
  let input: HTMLInputElement | undefined;
  let list: HTMLUListElement | undefined;
  const [models, setModels] = createSignal<string[]>([]);
  const [loading, setLoading] = createSignal(false);
  const [message, setMessage] = createSignal('');
  const [error, setError] = createSignal('');
  // Explicit opening shows all models; typing filters without replacing the draft.
  const choices = createMemo(() =>
    models().filter(
      (model) => !filtering() || model.toLowerCase().includes(props.value.toLowerCase()),
    ),
  );
  const expanded = () => open() && choices().length > 0;
  const select = (model: string) => {
    props.onChange(model);
    setOpen(false);
    input?.focus();
  };
  const onKeyDown: JSX.EventHandler<HTMLInputElement, KeyboardEvent> = (event) => {
    if (event.isComposing) return;
    if ((event.key === 'ArrowDown' || event.key === 'ArrowUp') && models().length > 0) {
      event.preventDefault();
      if (!expanded()) {
        setFiltering(false);
        setActive(event.key === 'ArrowDown' ? 0 : models().length - 1);
        setOpen(true);
      } else {
        setActive(
          (value) =>
            (value + (event.key === 'ArrowDown' ? 1 : -1) + choices().length) % choices().length,
        );
      }
    } else if (event.key === 'Enter' && expanded()) {
      event.preventDefault();
      const model = choices()[active()];
      if (model !== undefined) select(model);
    } else if (event.key === 'Escape' && open()) {
      event.preventDefault();
      event.stopPropagation();
      setOpen(false);
    } else if (event.key === 'Tab') {
      setOpen(false);
    }
  };
  createEffect(
    () => (expanded() ? active() : -1),
    (index) => {
      if (index >= 0) list?.children[index]?.scrollIntoView({ block: 'nearest' });
    },
  );
  let controller: AbortController | undefined;
  let generation = 0;
  const query = (): LlmModelQuery => ({
    base_url: props.baseUrl.trim(),
    backend_type: props.backendType.trim(),
    auth_type: props.authType.trim(),
    api_key: props.apiKey.trim(),
  });
  const canFetch = () => {
    const value = query();
    return !!(
      value.base_url &&
      value.backend_type &&
      value.auth_type &&
      (value.auth_type === 'none' || value.api_key)
    );
  };

  createEffect(
    () => query(),
    () => {
      generation++;
      controller?.abort();
      setModels([]);
      setOpen(false);
      setMessage('');
      setError('');
      setLoading(false);
    },
  );
  onCleanup(() => {
    generation++;
    controller?.abort();
  });

  const loadModels = async () => {
    const current = ++generation;
    controller?.abort();
    controller = new AbortController();
    setLoading(true);
    setError('');
    setMessage('');
    setModels([]);
    setOpen(false);
    try {
      const result = await fetchLlmModels(query(), controller.signal);
      if (current !== generation) return;
      const choices = [...new Set(result.models)].sort((a, b) => a.localeCompare(b));
      setModels(choices);
      setMessage(
        result.truncated
          ? (t('llmModelsTruncated') as string)
          : choices.length
            ? (props.readyMessage ?? (t('llmModelsReady') as string))
            : (t('llmModelsEmpty') as string),
      );
    } catch (cause) {
      if (current !== generation) return;
      const code = cause instanceof Error ? cause.message : '';
      const messages = {
        credentials_required: 'llmModelsCredentials',
        auth_failed: 'llmModelsAuthFailed',
        unsupported: 'llmModelsUnsupported',
        busy: 'llmModelsBusy',
        timeout: 'llmModelsTimeout',
        rate_limited: 'llmModelsRateLimited',
        response_too_large: 'llmModelsTooLarge',
        invalid_response: 'llmModelsInvalidResponse',
        invalid_request: 'llmModelsInvalidRequest',
      } as const;
      const key =
        cause instanceof Error && cause.name === 'TimeoutError'
          ? 'llmModelsTimeout'
          : (messages[code as keyof typeof messages] ?? 'llmModelsFailed');
      setError(t(key) as string);
    } finally {
      if (current === generation) setLoading(false);
    }
  };

  return (
    <div class="model-field flex min-w-0 flex-col gap-1.5">
      <Field label={props.label} hint={t('llmModelsHint')}>
        {({ id }) => (
          <div class="relative">
            <input
              ref={input}
              id={id}
              role="combobox"
              aria-autocomplete="list"
              aria-expanded={expanded() ? 'true' : 'false'}
              aria-controls={listId}
              aria-activedescendant={
                expanded() && choices()[active()] !== undefined
                  ? `${listId}-${active()}`
                  : undefined
              }
              autocomplete="off"
              placeholder={props.placeholder}
              value={props.value}
              class="w-full rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] py-2 pl-3 pr-10 text-sm text-[var(--color-text-primary)] transition focus:border-[rgba(232,54,45,0.4)]"
              onInput={(event) => {
                props.onChange(event.currentTarget.value);
                setFiltering(true);
                setActive(0);
                setOpen(true);
              }}
              onKeyDown={onKeyDown}
              onBlur={() => setOpen(false)}
            />
            <button
              type="button"
              aria-label={t('llmModelsChoose') as string}
              aria-controls={listId}
              aria-expanded={expanded() ? 'true' : 'false'}
              disabled={models().length === 0}
              class="absolute inset-y-0 right-0 flex w-10 items-center justify-center text-[var(--color-text-secondary)] disabled:opacity-40"
              onPointerDown={(event) => event.preventDefault()}
              onClick={() => {
                input?.focus();
                setFiltering(false);
                setActive(Math.max(0, models().indexOf(props.value)));
                setOpen((value) => !value);
              }}
            >
              <ChevronDown size={16} />
            </button>
            <Show when={expanded()}>
              <ul
                ref={list}
                id={listId}
                role="listbox"
                aria-label={t('llmModelsChoose') as string}
                class="absolute z-50 mt-1 max-h-60 w-full overflow-auto overscroll-contain rounded-[var(--radius-sm)] border border-[var(--color-border-strong)] bg-[var(--color-bg-surface)] p-1 shadow-lg"
              >
                <For each={choices()}>
                  {(model, index) => (
                    <li
                      id={`${listId}-${index()}`}
                      role="option"
                      aria-selected={model === props.value ? 'true' : 'false'}
                      class={[
                        'cursor-pointer break-all rounded px-3 py-2 text-sm text-[var(--color-text-primary)]',
                        { 'bg-white/10': active() === index() },
                      ]}
                      onPointerMove={() => setActive(index())}
                      onPointerDown={(event) => event.preventDefault()}
                      onClick={() => select(model)}
                    >
                      {model}
                    </li>
                  )}
                </For>
              </ul>
            </Show>
          </div>
        )}
      </Field>
      <Button
        class="model-fetch-button self-start"
        size="sm"
        disabled={loading() || !canFetch()}
        onClick={() => void loadModels()}
      >
        {t(loading() ? 'llmModelsLoading' : 'llmModelsFetch')}
      </Button>
      <Show when={message()}>
        <small role="status" class="text-[var(--color-text-secondary)]">
          {message()}
        </small>
      </Show>
      <Show when={error()}>
        <small role="alert" class="text-[var(--color-danger)]">
          {error()}
        </small>
      </Show>
    </div>
  );
}
