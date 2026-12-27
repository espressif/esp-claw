import type { JSX } from '@solidjs/web';
import { createSignal, createUniqueId, For, onSettled, Show, type Component } from 'solid-js';
import type { Rule, ScheduleItem, ScheduleStatus } from '../../api/automation';
import { t } from '../../i18n';
import { routedRules } from '../../state/automation';
import { TextArea } from '../ui/FormField';
import { STATUS_KEYS } from './describe';

const STATUS_CLASSES: Record<ScheduleStatus, string> = {
  scheduled: 'text-[var(--color-green)] border-[rgba(104,211,145,0.25)] bg-[var(--color-green-dim)]',
  running: 'text-[var(--color-accent)] border-[var(--color-border-accent)] bg-[var(--color-accent-dim)]',
  paused: 'text-[var(--color-orange)] border-[var(--color-border-subtle)] bg-white/[0.03]',
  completed: 'text-[var(--color-text-secondary)] border-[var(--color-border-subtle)] bg-white/[0.03]',
  error: 'text-[var(--color-danger)] border-[var(--color-border-accent)] bg-[var(--color-accent-dim)]',
  disabled: 'text-[var(--color-text-muted)] border-[var(--color-border-subtle)] bg-white/[0.02]',
};

export const Badge: Component<{ class?: string; title?: string; children: JSX.Element }> = (props) => (
  <span
    class={`inline-flex items-center rounded-full border px-2 py-px text-[0.7rem] font-medium ${props.class ?? 'text-[var(--color-text-secondary)] border-[var(--color-border-subtle)] bg-white/[0.03]'}`}
    title={props.title}
  >
    {props.children}
  </span>
);

export const StatusBadge: Component<{ status: ScheduleStatus }> = (props) => (
  <Badge class={STATUS_CLASSES[props.status]}>{t(STATUS_KEYS[props.status])}</Badge>
);

export const IdChip: Component<{ id: string; href?: string }> = (props) => (
  <a
    href={props.href ?? '#rules'}
    class="inline-flex max-w-full truncate rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-white/[0.04] px-1.5 py-px font-mono text-[0.72rem] text-[var(--color-text-secondary)] hover:text-[var(--color-text-primary)]"
  >
    {props.id}
  </a>
);

/** Rules a fire of this schedule reaches; `rules` is null while the router is unavailable. */
export const LinkedRules: Component<{ item: ScheduleItem; rules: Rule[] | null }> = (props) => {
  const routed = () => (props.rules ? routedRules(props.rules, props.item) : []);
  return (
    <Show when={props.rules}>
      <Show
        when={routed().length}
        fallback={<p class="m-0 text-[0.75rem] text-[var(--color-orange)]">{t('autoNoRoute')}</p>}
      >
        <div class="flex flex-wrap items-center gap-1.5 text-[0.75rem] text-[var(--color-text-muted)]">
          <span>{t('autoRoutedTo')}</span>
          <For each={routed()}>{(rule) => <IdChip id={rule.id} />}</For>
        </div>
      </Show>
    </Show>
  );
};

export type JsonTracker = (id: string, valid: boolean) => void;

/** Creates the validity tracker a form uses to block submission while any JSON field is invalid. */
export function createJsonTracker() {
  const [invalid, setInvalid] = createSignal<ReadonlySet<string>>(new Set());
  const track: JsonTracker = (id, valid) =>
    setInvalid((previous) => {
      if (valid !== previous.has(id)) return previous;
      const next = new Set(previous);
      if (valid) next.delete(id);
      else next.add(id);
      return next;
    });
  return { track, hasErrors: () => invalid().size > 0 };
}

type JsonFieldProps = {
  label: JSX.Element;
  value: unknown;
  onChange: (value: unknown) => void;
  track: JsonTracker;
  requireObject?: boolean;
  hint?: JSX.Element;
  full?: boolean;
};

/** JSON editor that only commits parseable values and reports invalid text to its form. */
export const JsonField: Component<JsonFieldProps> = (props) => {
  const id = createUniqueId();
  const [text, setText] = createSignal(JSON.stringify(props.value ?? {}, null, 2));
  const [error, setError] = createSignal(false);
  onSettled(() => () => props.track(id, true));
  const update = (next: string) => {
    setText(next);
    try {
      const value: unknown = JSON.parse(next || (props.requireObject ? '{}' : 'null'));
      const isObject = !!value && typeof value === 'object' && !Array.isArray(value);
      if (props.requireObject && !isObject) throw new Error('object required');
      setError(false);
      props.track(id, true);
      props.onChange(value);
    } catch {
      setError(true);
      props.track(id, false);
    }
  };
  return (
    <TextArea
      label={props.label}
      hint={props.hint}
      full={props.full}
      value={text()}
      inputClass="min-h-[88px]"
      error={error() ? (t(props.requireObject ? 'autoIssueJsonObject' : 'autoIssueJson') as string) : undefined}
      onInput={(event) => update(event.currentTarget.value)}
    />
  );
};
