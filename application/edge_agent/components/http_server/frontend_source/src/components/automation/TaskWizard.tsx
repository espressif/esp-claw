import { createSignal, createStore, For, onSettled, Show, type Component } from 'solid-js';
import {
  createSchedule,
  fetchRules,
  removeRules,
  saveRules,
  type Rule,
  type ScheduleItem,
} from '../../api/automation';
import { fetchWebimSessions, type WebImSession } from '../../api/client';
import { t, tf, type TKey } from '../../i18n';
import { appStatus } from '../../state/config';
import { blankTask, buildTask, taskRuleId, validateTask, type TaskDraft, type TaskMode } from '../../state/automation';
import { pushToast } from '../../state/toast';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { SelectInput, TextArea, TextInput } from '../ui/FormField';
import { Modal } from '../ui/Modal';
import { IdChip } from './AutomationParts';
import { automationErrorText, scheduleSummary } from './describe';
import { ScheduleTimingFields } from './ScheduleTimingFields';

const MODES: { id: TaskMode; title: TKey; description: TKey }[] = [
  { id: 'wake_agent', title: 'autoModeWake', description: 'autoModeWakeDesc' },
  { id: 'send_message', title: 'autoModeSend', description: 'autoModeSendDesc' },
  { id: 'run_script', title: 'autoModeScript', description: 'autoModeScriptDesc' },
];
const IM_CHANNELS = ['feishu', 'wechat', 'qq', 'telegram'];
const SESSION_SEPARATOR = '\n';

/** Adds the dedicated rule first so the schedule never fires unrouted; rolls the rule back on failure. */
async function createTask(task: { schedule: ScheduleItem; rule?: Rule }) {
  const rule = task.rule;
  if (rule) {
    const doc = await fetchRules();
    if (doc.rules.some((item) => item.id === rule.id)) throw new Error(tf('autoTaskRuleExists', { id: rule.id }));
    await saveRules([rule, ...doc.rules], doc.revision);
  }
  try {
    await createSchedule(task.schedule);
  } catch (err) {
    if (!rule) throw err;
    const reason = automationErrorText(err);
    const rolledBack = await removeRules([rule.id]).then(
      () => true,
      () => false,
    );
    throw new Error(tf(rolledBack ? 'autoTaskRolledBack' : 'autoTaskRollbackFailed', { reason, id: rule.id }));
  }
}

type Props = {
  scheduleIds: string[];
  onClose: () => void;
  onCreated: () => void;
};

export const TaskWizard: Component<Props> = (props) => {
  const [draft, setDraft] = createStore<TaskDraft>(blankTask());
  const [sessions, setSessions] = createSignal<WebImSession[]>([]);
  const [error, setError] = createSignal<string | null>(null);
  const [saving, setSaving] = createSignal(false);
  const messageMode = () => draft.mode !== 'run_script';
  const scriptPlaceholder = () => `${appStatus()?.storage_base_path ?? ''}/scripts/task.lua`;

  onSettled(() => {
    fetchWebimSessions('all')
      .then((page) => setSessions(page.items.filter((item) => item.source !== 'local' && item.chat_id)))
      .catch(() => undefined);
  });

  const create = async () => {
    const issue = validateTask(draft);
    if (issue) return setError(t(issue) as string);
    if (props.scheduleIds.includes(draft.schedule.id)) return setError(t('autoTaskIdExists') as string);
    setSaving(true);
    setError(null);
    try {
      await createTask(buildTask(draft));
      pushToast(t('autoTaskCreated') as string);
      props.onCreated();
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
      title={t('autoTaskWizard')}
      subtitle={t('autoTaskWizardHint')}
      actions={
        <>
          <Button onClick={props.onClose}>{t('chatCancel')}</Button>
          <Button variant="primary" disabled={saving()} onClick={() => void create()}>
            {saving() ? '…' : t('autoTaskCreate')}
          </Button>
        </>
      }
    >
      <div class="page-section space-y-5">
        <Banner kind="error" message={error() ?? undefined} />
        <div class="grid gap-2 sm:grid-cols-3" role="radiogroup" aria-label={t('autoTaskMode') as string}>
          <For each={MODES}>
            {(mode) => (
              <button
                type="button"
                role="radio"
                aria-checked={draft.mode === mode.id ? 'true' : 'false'}
                class={[
                  'rounded-[var(--radius-md)] border px-3 py-2.5 text-left transition',
                  draft.mode === mode.id
                    ? 'border-[var(--color-accent-soft)] bg-[var(--color-accent)]/10'
                    : 'border-[var(--color-border-subtle)] hover:bg-white/[0.03]',
                ].join(' ')}
                onClick={() => setDraft((draft) => { draft.mode = mode.id; })}
              >
                <span class="block text-[0.85rem] font-semibold text-[var(--color-text-primary)]">{t(mode.title)}</span>
                <span class="block mt-1 text-[0.72rem] leading-snug text-[var(--color-text-muted)]">
                  {t(mode.description)}
                </span>
              </button>
            )}
          </For>
        </div>
        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput
            label={t('autoScheduleId')}
            hint={t('autoTaskIdHint')}
            value={draft.schedule.id}
            placeholder="drink_water"
            onInput={(event) => setDraft((draft) => { draft.schedule.id = event.currentTarget.value.trim(); })}
          />
          <Show when={!messageMode()}>
            <TextInput
              label={t('autoScheduleText')}
              hint={t('autoScheduleTextHint')}
              value={draft.text}
              onInput={(event) => setDraft((draft) => { draft.text = event.currentTarget.value; })}
            />
          </Show>
          <Show when={messageMode()}>
            <TextArea
              full
              label={draft.mode === 'wake_agent' ? t('autoTaskPrompt') : t('autoTaskMessage')}
              inputClass="min-h-[72px] font-sans"
              value={draft.text}
              onInput={(event) => setDraft((draft) => { draft.text = event.currentTarget.value; })}
            />
            <Show when={sessions().length}>
              <SelectInput
                full
                label={t('autoTaskPickSession')}
                value=""
                onChange={(event) => {
                  const [channel, chatId] = event.currentTarget.value.split(SESSION_SEPARATOR);
                  if (channel && chatId) {
                    setDraft((state) => {
                      state.channel = channel;
                      state.chat_id = chatId;
                    });
                  }
                }}
              >
                <option value="">{t('autoTaskPickSessionPlaceholder')}</option>
                <For each={sessions()}>
                  {(item) => (
                    <option value={`${item.source}${SESSION_SEPARATOR}${item.chat_id}`}>
                      {`${item.alias || item.title || item.chat_id} · ${item.source}`}
                    </option>
                  )}
                </For>
              </SelectInput>
            </Show>
            <TextInput
              label={t('autoTaskChannel')}
              list="automation-im-channels"
              value={draft.channel}
              placeholder="feishu"
              onInput={(event) => setDraft((draft) => { draft.channel = event.currentTarget.value.trim(); })}
            />
            <TextInput
              label="chat_id"
              value={draft.chat_id}
              hint={t('autoTaskChatIdHint')}
              onInput={(event) => setDraft((draft) => { draft.chat_id = event.currentTarget.value.trim(); })}
            />
            <datalist id="automation-im-channels">
              <For each={IM_CHANNELS}>{(channel) => <option value={channel} />}</For>
            </datalist>
          </Show>
          <Show when={!messageMode()}>
            <TextInput
              full
              label={t('autoTaskScriptPath')}
              hint={t('autoTaskScriptPathHint')}
              value={draft.script_path}
              placeholder={scriptPlaceholder()}
              inputClass="font-mono"
              onInput={(event) => setDraft((draft) => { draft.script_path = event.currentTarget.value.trim(); })}
            />
            <TextArea
              full
              label={t('autoTaskScriptArgs')}
              inputClass="min-h-[72px]"
              value={draft.script_args}
              onInput={(event) => setDraft((draft) => { draft.script_args = event.currentTarget.value; })}
            />
          </Show>
        </div>
        <ScheduleTimingFields item={draft.schedule} onChange={(patch) => setDraft((draft) => { Object.assign(draft.schedule, patch); })} />
        <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-4 py-3 text-[0.8rem] text-[var(--color-text-secondary)] space-y-1.5">
          <div class="font-semibold text-[var(--color-text-primary)]">{t('autoTaskPreview')}</div>
          <div class="flex flex-wrap items-center gap-1.5">
            <span>{t('autoTaskPreviewSchedule')}</span>
            <IdChip id={draft.schedule.id || '—'} href="#schedules" />
            <span class="text-[var(--color-text-muted)]">{scheduleSummary(draft.schedule)}</span>
          </div>
          <div class="flex flex-wrap items-center gap-1.5">
            <Show when={taskRuleId(draft)} fallback={<span>{t('autoTaskPreviewReuse')}</span>}>
              <span>{t('autoTaskPreviewRule')}</span>
              <IdChip id={draft.schedule.id ? taskRuleId(draft) : '—'} />
            </Show>
          </div>
        </div>
      </div>
    </Modal>
  );
};
