import { ArrowDown, ArrowUp, Trash2 } from 'lucide-solid';
import { For, Match, Switch as SwitchCase, type Component } from 'solid-js';
import { RULE_ACTION_TYPES, type RuleAction, type RuleActionType } from '../../api/automation';
import { t } from '../../i18n';
import { Button } from '../ui/Button';
import { SelectInput, TextArea, TextInput } from '../ui/FormField';
import { Switch } from '../ui/Switch';
import { JsonField, type JsonTracker } from './AutomationParts';
import { ACTION_KEYS } from './describe';

const iconClass = 'w-3.5 h-3.5';

type Props = {
  action: RuleAction;
  index: number;
  count: number;
  track: JsonTracker;
  onInput: (key: string, value: unknown) => void;
  onType: (type: RuleActionType) => void;
  onFailOpen: (value: boolean) => void;
  onMove: (to: number) => void;
  onRemove: () => void;
};

/** One ordered rule action; unknown input keys are preserved because edits patch single keys. */
export const RuleActionFields: Component<Props> = (props) => {
  const value = (key: string) => {
    const raw = props.action.input?.[key];
    return raw === undefined || raw === null ? '' : String(raw);
  };
  const text = (key: string) => ({
    value: value(key),
    onInput: (event: InputEvent & { currentTarget: HTMLInputElement | HTMLTextAreaElement }) =>
      props.onInput(key, event.currentTarget.value),
  });
  const json = (key: string, label: string, requireObject = true) => (
    <JsonField
      full
      label={label}
      value={props.action.input?.[key] ?? (requireObject ? {} : null)}
      requireObject={requireObject}
      track={props.track}
      onChange={(next) => props.onInput(key, next)}
    />
  );

  return (
    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.015] p-3 space-y-3">
      <div class="flex flex-wrap items-end gap-2">
        <span class="pb-2 font-mono text-[0.75rem] text-[var(--color-text-muted)]">#{props.index + 1}</span>
        <SelectInput
          fieldClass="min-w-[11rem] flex-1"
          aria-label={t('autoActionType') as string}
          value={props.action.type}
          onChange={(event) => props.onType(event.currentTarget.value as RuleActionType)}
        >
          <For each={RULE_ACTION_TYPES}>{(type) => <option value={type}>{t(ACTION_KEYS[type])}</option>}</For>
        </SelectInput>
        <Switch
          class="pb-2"
          label={t('autoFailOpen') as string}
          checked={!!props.action.fail_open}
          onChange={props.onFailOpen}
        />
        <div class="ml-auto flex items-center pb-1">
          <Button size="xs" variant="ghost" disabled={props.index === 0} onClick={() => props.onMove(props.index - 1)}>
            <ArrowUp class={iconClass} />
          </Button>
          <Button
            size="xs"
            variant="ghost"
            disabled={props.index === props.count - 1}
            onClick={() => props.onMove(props.index + 1)}
          >
            <ArrowDown class={iconClass} />
          </Button>
          <Button size="xs" variant="danger-ghost" disabled={props.count === 1} onClick={props.onRemove}>
            <Trash2 class={iconClass} />
          </Button>
        </div>
      </div>
      <div class="grid gap-3 sm:grid-cols-2">
        <SwitchCase>
          <Match when={props.action.type === 'agent_input'}>
            <TextArea full label={t('autoInputText')} inputClass="min-h-[72px]" {...text('text')} />
            <TextInput label="session_id" hint={t('autoSessionIdHint')} {...text('session_id')} />
          </Match>
          <Match when={props.action.type === 'im_send'}>
            <TextArea full label={t('autoInputMessage')} inputClass="min-h-[72px]" {...text('message')} />
            <TextInput label="channel" placeholder={t('autoReplyToSource') as string} {...text('channel')} />
            <TextInput label="chat_id" placeholder={t('autoReplyToSource') as string} {...text('chat_id')} />
          </Match>
          <Match when={props.action.type === 'run_script'}>
            <TextInput full label={t('autoTaskScriptPath')} inputClass="font-mono" {...text('path')} />
            {json('args', t('autoTaskScriptArgs') as string)}
            <TextInput
              label="timeout_ms"
              type="number"
              min="1"
              max="30000"
              hint={t('autoTimeoutHint')}
              value={value('timeout_ms')}
              onInput={(event) => {
                const raw = event.currentTarget.value;
                props.onInput('timeout_ms', raw === '' ? undefined : Number(raw));
              }}
            />
          </Match>
          <Match when={props.action.type === 'emit_event'}>
            <TextInput label="source" {...text('source')} />
            <TextInput label="event_type" {...text('event_type')} />
            <TextInput label="source_channel" {...text('source_channel')} />
            <TextInput label="chat_id" {...text('chat_id')} />
            <TextInput full label="text" {...text('text')} />
            {json('payload', 'payload', false)}
          </Match>
          <Match when={props.action.type === 'app_command'}>
            <TextInput label="app_id" {...text('app_id')} />
            <TextInput label="command" {...text('command')} />
            {json('payload', 'payload')}
            <Switch
              label={t('autoAppReply') as string}
              checked={props.action.input?.reply === true}
              onChange={(next) => props.onInput('reply', next || undefined)}
            />
          </Match>
          <Match when={props.action.type === 'drop'}>
            <p class="m-0 text-[0.78rem] text-[var(--color-text-muted)] sm:col-span-2">{t('autoDropHint')}</p>
          </Match>
        </SwitchCase>
      </div>
    </div>
  );
};
