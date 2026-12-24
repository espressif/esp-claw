import { Plus } from '../ui/icons';
import { createSignal, createStore, For, Show, snapshot, type Component } from 'solid-js';
import type { Rule, RuleActionType, RuleMatchField, TextMatchRule } from '../../api/automation';
import { t } from '../../i18n';
import { blankAction, cleanRule, cloneJson, moveItem, RULE_MAX_ACTIONS, validateRule } from '../../state/automation';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { CollapsibleConfigBlock } from '../ui/ConfigBlocks';
import { SelectInput, TextInput } from '../ui/FormField';
import { Modal } from '../ui/Modal';
import { Switch } from '../ui/Switch';
import { createJsonTracker, JsonField } from './AutomationParts';
import { RuleActionFields } from './RuleActionFields';

const MATCH_INPUTS: { key: Exclude<RuleMatchField, 'text'>; suggestions: string[] }[] = [
  { key: 'event_type', suggestions: ['message', 'schedule', 'out_message', 'attachment_saved', 'startup'] },
  { key: 'event_key', suggestions: ['text'] },
  { key: 'source', suggestions: ['agent', 'scheduler', 'app'] },
  { key: 'channel', suggestions: ['web', 'feishu', 'wechat', 'qq', 'telegram', 'time'] },
  { key: 'chat_id', suggestions: [] },
  { key: 'content_type', suggestions: ['text', 'trigger'] },
];

type Props = {
  rule: Rule;
  /** Position in the draft list, or -1 for a new rule. */
  index: number;
  rules: Rule[];
  onClose: () => void;
  onApply: (rule: Rule) => void;
};

export const RuleEditor: Component<Props> = (props) => {
  const [rule, setRule] = createStore<Rule>(cloneJson(props.rule));
  const [error, setError] = createSignal<string | null>(null);
  const json = createJsonTracker();
  const matchValue = (key: RuleMatchField) => rule.match?.[key] ?? '';
  const setMatch = (key: RuleMatchField | 'text_match_rule', value: string) =>
    setRule((draft) => {
      draft.match ??= {};
      draft.match[key] = value as never;
    });

  const apply = () => {
    if (json.hasErrors()) return setError(t('autoIssueJson') as string);
    const cleaned = cleanRule(cloneJson(snapshot(rule)));
    const issue = validateRule(cleaned, props.rules, props.index);
    if (issue) return setError(t(issue) as string);
    props.onApply(cleaned);
  };

  return (
    <Modal
      open
      onClose={props.onClose}
      title={props.index < 0 ? t('autoRuleCreate') : t('autoRuleEdit')}
      subtitle={props.index < 0 ? undefined : props.rule.id}
      actions={
        <>
          <Button onClick={props.onClose}>{t('chatCancel')}</Button>
          <Button variant="primary" onClick={apply}>
            {t('autoRuleApply')}
          </Button>
        </>
      }
    >
      <div class="page-section space-y-5">
        <Banner kind="error" message={error() ?? undefined} />
        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput label={t('autoRuleId')} value={rule.id} onInput={(event) => setRule((draft) => { draft.id = event.currentTarget.value.trim(); })} />
          <TextInput
            label={t('autoRuleDescription')}
            value={rule.description ?? ''}
            onInput={(event) => setRule((draft) => { draft.description = event.currentTarget.value; })}
          />
          <Switch
            label={t('moduleEnabled') as string}
            checked={rule.enabled !== false}
            onChange={(enabled) => setRule((draft) => { draft.enabled = enabled; })}
          />
          <Switch
            label={t('autoConsume') as string}
            hint={t('autoConsumeHint') as string}
            checked={!!rule.consume_on_match}
            onChange={(consume) => setRule((draft) => { draft.consume_on_match = consume; })}
          />
        </div>
        <section class="space-y-3">
          <div>
            <h3 class="m-0 text-[0.9rem] font-semibold">{t('autoMatchTitle')}</h3>
            <p class="m-0 mt-1 text-[0.75rem] text-[var(--color-text-muted)]">{t('autoMatchHint')}</p>
          </div>
          <div class="grid gap-3 sm:grid-cols-2">
            <For each={MATCH_INPUTS}>
              {(input) => (
                <>
                  <TextInput
                    label={input.key}
                    list={`automation-match-${input.key}`}
                    placeholder={t('autoMatchAny') as string}
                    value={matchValue(input.key)}
                    onInput={(event) => setMatch(input.key, event.currentTarget.value)}
                  />
                  <datalist id={`automation-match-${input.key}`}>
                    <For each={input.suggestions}>{(value) => <option value={value} />}</For>
                  </datalist>
                </>
              )}
            </For>
            <TextInput
              label="text"
              placeholder={t('autoMatchAny') as string}
              value={matchValue('text')}
              onInput={(event) => setMatch('text', event.currentTarget.value)}
            />
            <SelectInput
              label="text_match_rule"
              value={rule.match?.text_match_rule ?? 'exact'}
              disabled={!matchValue('text')}
              onChange={(event) => setMatch('text_match_rule', event.currentTarget.value as TextMatchRule)}
            >
              <option value="exact">{t('autoTextExact')}</option>
              <option value="prefix">{t('autoTextPrefix')}</option>
            </SelectInput>
          </div>
        </section>
        <section class="space-y-3">
          <div>
            <h3 class="m-0 text-[0.9rem] font-semibold">{t('autoActionsTitle')}</h3>
            <p class="m-0 mt-1 text-[0.75rem] text-[var(--color-text-muted)]">{t('autoTemplateHint')}</p>
          </div>
          <For each={rule.actions}>
            {(action, index) => (
              <RuleActionFields
                action={action}
                index={index()}
                count={rule.actions.length}
                track={json.track}
                onInput={(key, value) =>
                  setRule((draft) => {
                    const target = draft.actions[index()]!;
                    target.input ??= {};
                    target.input[key] = value;
                  })
                }
                onType={(type: RuleActionType) =>
                  setRule((draft) => {
                    draft.actions[index()] = { ...blankAction(type), fail_open: action.fail_open };
                  })
                }
                onFailOpen={(value) => setRule((draft) => { draft.actions[index()]!.fail_open = value; })}
                onMove={(to) => setRule((draft) => { draft.actions = moveItem([...draft.actions], index(), to); })}
                onRemove={() => setRule((draft) => { draft.actions.splice(index(), 1); })}
              />
            )}
          </For>
          <Show when={rule.actions.length < RULE_MAX_ACTIONS}>
            <Button
              size="sm"
              onClick={() => setRule((draft) => { draft.actions.push(blankAction('im_send')); })}
            >
              <Plus class="w-3.5 h-3.5" />
              {t('autoActionAdd')}
            </Button>
          </Show>
        </section>
      </div>
      <CollapsibleConfigBlock title={t('sectionAdvanced') as string} defaultOpen={false}>
        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput
            full
            label="ack"
            hint={t('autoAckHint')}
            value={rule.ack ?? ''}
            onInput={(event) => setRule((draft) => { draft.ack = event.currentTarget.value; })}
          />
          <JsonField
            full
            label="vars"
            hint={t('autoVarsHint')}
            value={rule.vars ?? {}}
            requireObject
            track={json.track}
            onChange={(value) => setRule((draft) => { draft.vars = value as Record<string, unknown>; })}
          />
        </div>
      </CollapsibleConfigBlock>
    </Modal>
  );
};
