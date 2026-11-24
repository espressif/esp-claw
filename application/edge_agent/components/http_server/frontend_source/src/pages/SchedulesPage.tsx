import { Pause, Pencil, Play, Plus, RefreshCw, Trash2, WandSparkles, Zap } from 'lucide-solid';
import { createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';
import { createStore, reconcile } from 'solid-js/store';
import {
  deleteSchedule,
  fetchRules,
  fetchSchedules,
  removeRules,
  runScheduleAction,
  type Rule,
  type ScheduleAction,
  type ScheduleItem,
  type ScheduleList,
  type ScheduleState,
} from '../api/automation';
import { LinkedRules, StatusBadge } from '../components/automation/AutomationParts';
import { automationErrorText, errorCodeText, formatTime, scheduleSummary } from '../components/automation/describe';
import { ScheduleEditor } from '../components/automation/ScheduleEditor';
import { TaskWizard } from '../components/automation/TaskWizard';
import { TabShell } from '../components/layout/TabShell';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { Modal } from '../components/ui/Modal';
import { PageHeader } from '../components/ui/PageHeader';
import { Switch } from '../components/ui/Switch';
import { t, tf } from '../i18n';
import { blankSchedule, clockSynced, dedicatedRuleIds, scheduleDefinition } from '../state/automation';
import { appStatus } from '../state/config';
import { pushToast } from '../state/toast';

const POLL_INTERVAL_MS = 5000;
const iconClass = 'w-3.5 h-3.5';

type Editing = { item: ScheduleItem; creating: boolean };

export const SchedulesPage: Component = () => {
  const [list, setList] = createSignal<Omit<ScheduleList, 'items'> | null>(null);
  const [items, setItems] = createStore<ScheduleState[]>([]);
  const [rules, setRules] = createSignal<Rule[] | null>(null);
  const [error, setError] = createSignal<string | null>(null);
  const [busyId, setBusyId] = createSignal<string | null>(null);
  const [editing, setEditing] = createSignal<Editing | null>(null);
  const [wizardOpen, setWizardOpen] = createSignal(false);
  const [deleting, setDeleting] = createSignal<ScheduleState | null>(null);
  const [cascade, setCascade] = createSignal(true);
  const routerAvailable = () => !!appStatus()?.automation?.router;
  const idle = () => !editing() && !wizardOpen() && !deleting() && !busyId();
  const deletingRuleIds = () => {
    const item = deleting();
    return item && rules() ? dedicatedRuleIds(rules()!, item) : [];
  };

  const load = async () => {
    try {
      const [schedules, ruleDoc] = await Promise.all([
        fetchSchedules(),
        routerAvailable() ? fetchRules().catch(() => null) : Promise.resolve(null),
      ]);
      setList({ enabled: schedules.enabled, now_ms: schedules.now_ms });
      setItems(reconcile(schedules.items, { key: 'id' }));
      setRules(ruleDoc?.rules ?? null);
      setError(null);
    } catch (err) {
      setError(automationErrorText(err));
    }
  };

  onMount(() => {
    void load();
    const timer = window.setInterval(() => {
      if (!document.hidden && idle()) void load();
    }, POLL_INTERVAL_MS);
    onCleanup(() => window.clearInterval(timer));
  });

  const act = async (item: ScheduleState, action: ScheduleAction) => {
    setBusyId(item.id);
    try {
      await runScheduleAction(item.id, action);
      if (action === 'trigger') pushToast(t('autoTriggered') as string);
      await load();
    } catch (err) {
      pushToast(automationErrorText(err), 'error', 6000);
    } finally {
      setBusyId(null);
    }
  };

  const confirmDelete = async () => {
    const item = deleting();
    if (!item) return;
    const ruleIds = cascade() ? deletingRuleIds() : [];
    setBusyId(item.id);
    try {
      await deleteSchedule(item.id);
      if (ruleIds.length) await removeRules(ruleIds);
      pushToast(t('autoScheduleDeleted') as string);
      setDeleting(null);
      await load();
    } catch (err) {
      pushToast(automationErrorText(err), 'error', 6000);
    } finally {
      setBusyId(null);
    }
  };

  const closeEditors = () => {
    setEditing(null);
    setWizardOpen(false);
    void load();
  };

  return (
    <TabShell>
      <PageHeader
        title={t('navSchedules') as string}
        description={t('autoSchedulesDescription') as string}
        actions={
          <>
            <Button size="sm" variant="ghost" onClick={() => void load()} title={t('memoryRefresh') as string}>
              <RefreshCw class={iconClass} />
            </Button>
            <Button
              size="sm"
              disabled={!list()?.enabled}
              onClick={() => setEditing({ item: blankSchedule(), creating: true })}
            >
              <Plus class={iconClass} />
              {t('autoScheduleCreate')}
            </Button>
            <Button size="sm" variant="primary" disabled={!list()?.enabled} onClick={() => setWizardOpen(true)}>
              <WandSparkles class={iconClass} />
              {t('autoTaskWizard')}
            </Button>
          </>
        }
      />
      <div class="page-inset pt-4 space-y-3 empty:hidden">
        <Banner kind="error" message={error() ?? undefined} />
        <Show when={list() && !list()!.enabled}>
          <Banner kind="info">
            {t('autoSchedulerDisabled')} <a href="#services">{t('navServices')}</a>
          </Banner>
        </Show>
        <Show when={list()?.enabled && !clockSynced(list()!.now_ms)}>
          <Banner kind="info" message={t('autoClockNotSynced') as string} />
        </Show>
      </div>
      <Show when={list()?.enabled}>
        <p class="page-inset mt-3 mb-0 text-[0.75rem] text-[var(--color-text-muted)]">
          {tf('autoDeviceTime', { time: formatTime(list()!.now_ms) })}
        </p>
      </Show>
      <Show when={list()?.enabled && items.length === 0}>
        <p class="page-section m-0 text-[0.85rem] text-[var(--color-text-muted)]">{t('autoSchedulesEmpty')}</p>
      </Show>
      <div class="mt-2">
        <For each={items}>
          {(item) => (
            <div class="page-inset flex flex-wrap items-start gap-3 border-t border-[var(--color-border-subtle)] py-3">
              <div class="min-w-0 flex-1 space-y-1">
                <div class="flex flex-wrap items-center gap-2">
                  <span class="truncate font-mono text-[0.9rem] font-semibold">{item.id}</span>
                  <StatusBadge status={item.status} />
                </div>
                <div class="text-[0.82rem] text-[var(--color-text-secondary)]">
                  {scheduleSummary(item)}
                  <Show when={item.text}>
                    <span class="text-[var(--color-text-muted)]"> · {item.text}</span>
                  </Show>
                </div>
                <div class="flex flex-wrap gap-x-4 gap-y-0.5 text-[0.75rem] text-[var(--color-text-muted)]">
                  <span>{tf('autoNextRun', { time: formatTime(item.next_fire_ms) })}</span>
                  <span>{tf('autoLastRun', { time: formatTime(item.last_fire_ms) })}</span>
                  <span>{tf('autoRunCount', { count: item.run_count, max: item.max_runs || '∞' })}</span>
                  <Show when={item.missed_count}>
                    <span>{tf('autoMissed', { count: item.missed_count })}</span>
                  </Show>
                  <Show when={item.last_error_code}>
                    <span class="text-[var(--color-danger)]">
                      {tf('autoLastError', { error: errorCodeText(item.last_error_code) })}
                    </span>
                  </Show>
                </div>
                <LinkedRules item={item} rules={rules()} />
              </div>
              <div class="flex shrink-0 items-center gap-1">
                <Switch
                  checked={item.enabled}
                  disabled={busyId() === item.id}
                  onChange={(enabled) => void act(item, enabled ? 'enable' : 'disable')}
                />
                <Show
                  when={item.status === 'paused'}
                  fallback={
                    <Button
                      size="xs"
                      variant="ghost"
                      title={t('autoPause') as string}
                      disabled={busyId() === item.id || !item.enabled}
                      onClick={() => void act(item, 'pause')}
                    >
                      <Pause class={iconClass} />
                    </Button>
                  }
                >
                  <Button
                    size="xs"
                    variant="ghost"
                    title={t('autoResume') as string}
                    disabled={busyId() === item.id}
                    onClick={() => void act(item, 'resume')}
                  >
                    <Play class={iconClass} />
                  </Button>
                </Show>
                <Button
                  size="xs"
                  variant="ghost"
                  title={t('autoTrigger') as string}
                  disabled={busyId() === item.id}
                  onClick={() => void act(item, 'trigger')}
                >
                  <Zap class={iconClass} />
                </Button>
                <Button
                  size="xs"
                  variant="ghost"
                  title={t('autoEdit') as string}
                  onClick={() => setEditing({ item: scheduleDefinition(item), creating: false })}
                >
                  <Pencil class={iconClass} />
                </Button>
                <Button
                  size="xs"
                  variant="danger-ghost"
                  title={t('fileDelete') as string}
                  disabled={busyId() === item.id}
                  onClick={() => {
                    setCascade(true);
                    setDeleting(item);
                  }}
                >
                  <Trash2 class={iconClass} />
                </Button>
              </div>
            </div>
          )}
        </For>
      </div>
      <Show when={editing()} keyed>
        {(value) => (
          <ScheduleEditor
            item={value.item}
            creating={value.creating}
            rules={rules()}
            onClose={() => setEditing(null)}
            onSaved={closeEditors}
          />
        )}
      </Show>
      <Show when={wizardOpen()}>
        <TaskWizard
          scheduleIds={items.map((item) => item.id)}
          onClose={() => setWizardOpen(false)}
          onCreated={closeEditors}
        />
      </Show>
      <Modal
        open={!!deleting()}
        onClose={() => setDeleting(null)}
        widthClass="w-full max-w-md"
        title={t('autoScheduleDeleteTitle')}
        subtitle={deleting()?.id}
        actions={
          <>
            <Button onClick={() => setDeleting(null)}>{t('chatCancel')}</Button>
            <Button variant="primary" disabled={!!busyId()} onClick={() => void confirmDelete()}>
              {t('fileDelete')}
            </Button>
          </>
        }
      >
        <div class="page-section space-y-3 text-[0.85rem] text-[var(--color-text-secondary)]">
          <p class="m-0">{t('autoScheduleDeleteBody')}</p>
          <Show when={deletingRuleIds().length}>
            <Switch
              checked={cascade()}
              onChange={setCascade}
              label={tf('autoScheduleDeleteRules', { ids: deletingRuleIds().join(', ') })}
              hint={t('autoScheduleDeleteRulesHint') as string}
            />
          </Show>
        </div>
      </Modal>
    </TabShell>
  );
};
