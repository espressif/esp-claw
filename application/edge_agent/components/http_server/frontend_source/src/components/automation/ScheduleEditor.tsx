import { createSignal, createStore, type Component } from 'solid-js';
import { createSchedule, updateSchedule, type Rule, type ScheduleItem, type SessionPolicy } from '../../api/automation';
import { t } from '../../i18n';
import { scheduleDefinition, validateSchedule } from '../../state/automation';
import { pushToast } from '../../state/toast';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { CollapsibleConfigBlock } from '../ui/ConfigBlocks';
import { SelectInput, TextArea, TextInput } from '../ui/FormField';
import { Modal } from '../ui/Modal';
import { Switch } from '../ui/Switch';
import { LinkedRules } from './AutomationParts';
import { automationErrorText } from './describe';
import { ScheduleTimingFields } from './ScheduleTimingFields';

const SESSION_POLICIES: SessionPolicy[] = ['trigger', 'chat', 'global', 'ephemeral', 'nosave'];
type TextField = 'id' | 'text' | 'event_type' | 'event_key' | 'source_channel' | 'chat_id' | 'content_type' | 'payload_json';

type Props = {
  /** Existing definition to edit, or a blank one to create. */
  item: ScheduleItem;
  creating: boolean;
  rules: Rule[] | null;
  onClose: () => void;
  onSaved: () => void;
};

export const ScheduleEditor: Component<Props> = (props) => {
  const [draft, setDraft] = createStore<ScheduleItem>({ ...props.item });
  const [error, setError] = createSignal<string | null>(null);
  const [saving, setSaving] = createSignal(false);
  const text = (field: TextField) => ({
    value: draft[field],
    onInput: (event: InputEvent & { currentTarget: HTMLInputElement | HTMLTextAreaElement }) =>
      setDraft((state) => {
        state[field] = event.currentTarget.value;
      }),
  });

  const save = async () => {
    const definition = scheduleDefinition(draft);
    const issue = validateSchedule(definition);
    if (issue) {
      setError(t(issue) as string);
      return;
    }
    setSaving(true);
    setError(null);
    try {
      await (props.creating ? createSchedule(definition) : updateSchedule(definition));
      pushToast(t('autoScheduleSaved') as string);
      props.onSaved();
    } catch (err) {
      setError(automationErrorText(err));
    } finally {
      setSaving(false);
    }
  };

  return (
    <Modal
      open
      onClose={props.onClose}
      title={props.creating ? t('autoScheduleCreate') : t('autoScheduleEdit')}
      subtitle={props.creating ? undefined : draft.id}
      actions={
        <>
          <Button onClick={props.onClose}>{t('chatCancel')}</Button>
          <Button variant="primary" disabled={saving()} onClick={() => void save()}>
            {saving() ? '…' : t('chatSave')}
          </Button>
        </>
      }
    >
      <div class="page-section space-y-5">
        <Banner kind="error" message={error() ?? undefined} />
        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput
            label={t('autoScheduleId')}
            disabled={!props.creating}
            hint={t('autoScheduleIdHint')}
            {...text('id')}
          />
          <div class="flex items-end pb-2">
            <Switch
              label={t('moduleEnabled') as string}
              checked={draft.enabled}
              onChange={(enabled) => setDraft((state) => { state.enabled = enabled; })}
            />
          </div>
          <TextInput full label={t('autoScheduleText')} hint={t('autoScheduleTextHint')} {...text('text')} />
        </div>
        <ScheduleTimingFields item={draft} onChange={(patch) => setDraft((draft) => { Object.assign(draft, patch); })} />
        <LinkedRules item={draft} rules={props.rules} />
      </div>
      <CollapsibleConfigBlock title={t('autoEventAdvanced') as string} defaultOpen={false}>
        <p class="mt-0 mb-4 text-[0.75rem] text-[var(--color-text-muted)]">{t('autoEventAdvancedHint')}</p>
        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput label="event_type" placeholder="schedule" {...text('event_type')} />
          <TextInput label="event_key" placeholder={draft.id || 'id'} {...text('event_key')} />
          <TextInput label="source_channel" placeholder="time" {...text('source_channel')} />
          <TextInput label="chat_id" {...text('chat_id')} />
          <TextInput label="content_type" placeholder="trigger" {...text('content_type')} />
          <SelectInput
            label="session_policy"
            value={draft.session_policy}
            onChange={(event) =>
              setDraft((state) => {
                state.session_policy = event.currentTarget.value as SessionPolicy;
              })
            }
          >
            {SESSION_POLICIES.map((policy) => (
              <option value={policy}>{policy}</option>
            ))}
          </SelectInput>
          <TextArea full label="payload_json" inputClass="min-h-[72px]" {...text('payload_json')} />
        </div>
      </CollapsibleConfigBlock>
    </Modal>
  );
};
