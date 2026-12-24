import { ArrowDown, ArrowUp, Pencil, Plus, RefreshCw, Trash2 } from '../components/ui/icons';
import { createMemo, createSignal, For, onSettled, Show, type Component } from 'solid-js';
import { ApiError } from '../api/client';
import { fetchRules, fetchSchedules, saveRules, type Rule, type RulesDocument, type ScheduleState } from '../api/automation';
import { Badge, IdChip } from '../components/automation/AutomationParts';
import { actionSummary, automationErrorText } from '../components/automation/describe';
import { RuleEditor } from '../components/automation/RuleEditor';
import { TabShell } from '../components/layout/TabShell';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { Switch } from '../components/ui/Switch';
import { t, tf } from '../i18n';
import { appStatus } from '../state/config';
import { blankRule, cleanRule, cloneJson, CORE_RULE_IDS, moveItem, RULE_MAX_COUNT, schedulesByRule, validateRule } from '../state/automation';
import { useDirtyTracker } from '../state/dirty';
import { pushToast } from '../state/toast';

const iconClass = 'w-3.5 h-3.5';

type Editing = { rule: Rule; index: number };

function matchSummary(rule: Rule): string {
  const match = rule.match ?? {};
  const parts = Object.entries(match)
    .filter(([key, value]) => key !== 'text_match_rule' && value)
    .map(([key, value]) => (key === 'text' && match.text_match_rule === 'prefix' ? `text^=${value}` : `${key}=${value}`));
  return parts.length ? parts.join(' · ') : (t('autoMatchAll') as string);
}

export const RulesPage: Component = () => {
  const [baseline, setBaseline] = createSignal<RulesDocument | null>(null);
  const [draft, setDraft] = createSignal<Rule[]>([]);
  const [schedules, setSchedules] = createSignal<ScheduleState[]>([]);
  const [loadError, setLoadError] = createSignal<string | null>(null);
  const [saveError, setSaveError] = createSignal<string | null>(null);
  const [conflict, setConflict] = createSignal(false);
  const [saving, setSaving] = createSignal(false);
  const [editing, setEditing] = createSignal<Editing | null>(null);
  const dirty = createMemo(() => !!baseline() && JSON.stringify(draft()) !== JSON.stringify(baseline()!.rules));
  const triggers = createMemo(() => schedulesByRule(draft(), schedules()));
  useDirtyTracker('rules', dirty);

  const load = async () => {
    if (dirty() && !window.confirm(t('unsavedConfirmLeave'))) return;
    try {
      const [doc, list] = await Promise.all([
        fetchRules(),
        appStatus()?.automation.scheduler ? fetchSchedules().catch(() => null) : Promise.resolve(null),
      ]);
      setBaseline(doc);
      setDraft(cloneJson(doc.rules));
      setSchedules(list?.items ?? []);
      setLoadError(null);
      setSaveError(null);
      setConflict(false);
    } catch (err) {
      setLoadError(automationErrorText(err));
    }
  };

  onSettled(() => void load());

  const isCore = (rule: Rule) => CORE_RULE_IDS.includes(rule.id);
  const update = (index: number, rule: Rule) => setDraft(draft().map((item, position) => (position === index ? rule : item)));
  const setEnabled = (index: number, enabled: boolean) => {
    const rule = draft()[index]!;
    if (!enabled && isCore(rule) && !window.confirm(tf('autoCoreDisableConfirm', { id: rule.id }))) return;
    update(index, { ...rule, enabled });
  };
  const remove = (index: number) => {
    const rule = draft()[index]!;
    const message = isCore(rule) ? tf('autoCoreDeleteConfirm', { id: rule.id }) : tf('autoRuleDeleteConfirm', { id: rule.id });
    if (!window.confirm(message)) return;
    setDraft(draft().filter((_, position) => position !== index));
  };
  const apply = (rule: Rule) => {
    const target = editing();
    if (!target) return;
    if (target.index < 0) setDraft([...draft(), rule]);
    else update(target.index, rule);
    setEditing(null);
  };

  const save = async () => {
    const doc = baseline();
    if (!doc) return;
    const rules = draft().map(cleanRule);
    for (const [index, rule] of rules.entries()) {
      const issue = validateRule(rule, rules, index);
      if (issue) {
        setSaveError(`${rule.id || `#${index + 1}`}: ${t(issue)}`);
        return;
      }
    }
    setSaving(true);
    setSaveError(null);
    try {
      const { revision } = await saveRules(rules, doc.revision);
      setBaseline({ revision, rules });
      setDraft(cloneJson(rules));
      pushToast(t('autoRulesSaved') as string);
    } catch (err) {
      if (err instanceof ApiError && err.message === 'revision_conflict') setConflict(true);
      else setSaveError(automationErrorText(err));
    } finally {
      setSaving(false);
    }
  };

  const discard = () => {
    const doc = baseline();
    if (doc) setDraft(cloneJson(doc.rules));
    setSaveError(null);
  };

  return (
    <TabShell>
      <PageHeader
        title={t('navRules') as string}
        description={t('autoRulesDescription') as string}
        actions={
          <>
            <Button size="sm" variant="ghost" onClick={() => void load()} title={t('memoryRefresh') as string}>
              <RefreshCw class={iconClass} />
            </Button>
            <Button
              size="sm"
              variant="primary"
              disabled={!baseline() || draft().length >= RULE_MAX_COUNT}
              title={draft().length >= RULE_MAX_COUNT ? tf('autoRulesLimit', { max: RULE_MAX_COUNT }) : undefined}
              onClick={() => setEditing({ rule: blankRule(), index: -1 })}>
              <Plus class={iconClass} />
              {t('autoRuleCreate')}
            </Button>
          </>
        }
      />
      <div class="page-inset pt-4 space-y-3 empty:hidden">
        <Banner kind="error" message={loadError() ?? undefined} />
        <Show when={conflict()}>
          <Banner kind="error">
            <div class="flex flex-wrap items-center gap-3">
              <span class="flex-1">{t('autoRulesConflict')}</span>
              <Button size="xs" onClick={() => void load()}>
                {t('autoReload')}
              </Button>
            </div>
          </Banner>
        </Show>
        <Banner kind="info" message={t('autoRulesOrderHint') as string} />
      </div>
      <Show when={baseline() && draft().length === 0}>
        <p class="page-section m-0 text-[0.85rem] text-[var(--color-text-muted)]">{t('autoRulesEmpty')}</p>
      </Show>
      <div class="mt-2">
        <For each={draft()}>
          {(rule, index) => (
            <div
              id={`rule-${rule.id}`}
              class={[
                'page-inset flex flex-wrap items-start gap-3 border-t border-[var(--color-border-subtle)] py-3',
                rule.enabled === false ? 'opacity-60' : '',
              ].join(' ')}
            >
              <span class="w-6 pt-0.5 font-mono text-[0.75rem] text-[var(--color-text-muted)]">{index() + 1}</span>
              <div class="min-w-0 flex-1 space-y-1">
                <div class="flex flex-wrap items-center gap-2">
                  <span class="truncate font-mono text-[0.9rem] font-semibold">{rule.id}</span>
                  <Show when={isCore(rule)}>
                    <Badge class="text-[var(--color-orange)]">{t('autoCoreRule')}</Badge>
                  </Show>
                  <Show when={rule.consume_on_match}>
                    <Badge title={t('autoConsumeHint') as string}>{t('autoConsume')}</Badge>
                  </Show>
                </div>
                <Show when={rule.description}>
                  <div class="text-[0.8rem] text-[var(--color-text-secondary)]">{rule.description}</div>
                </Show>
                <div class="font-mono text-[0.75rem] text-[var(--color-text-muted)] break-all">{matchSummary(rule)}</div>
                <For each={rule.actions}>
                  {(action) => <div class="text-[0.78rem] text-[var(--color-text-secondary)] break-all">→ {actionSummary(action)}</div>}
                </For>
                <Show when={triggers().get(rule.id)?.length}>
                  <div class="flex flex-wrap items-center gap-1.5 text-[0.75rem] text-[var(--color-text-muted)]">
                    <span>{t('autoTriggeredBy')}</span>
                    <For each={triggers().get(rule.id)}>{(id) => <IdChip id={id} href="#schedules" />}</For>
                  </div>
                </Show>
              </div>
              <div class="flex shrink-0 items-center gap-1">
                <Switch checked={rule.enabled !== false} onChange={(enabled) => setEnabled(index(), enabled)} />
                <Button
                  size="xs"
                  variant="ghost"
                  disabled={index() === 0}
                  onClick={() => setDraft(moveItem(draft(), index(), index() - 1))}
                >
                  <ArrowUp class={iconClass} />
                </Button>
                <Button
                  size="xs"
                  variant="ghost"
                  disabled={index() === draft().length - 1}
                  onClick={() => setDraft(moveItem(draft(), index(), index() + 1))}
                >
                  <ArrowDown class={iconClass} />
                </Button>
                <Button
                  size="xs"
                  variant="ghost"
                  title={t('autoEdit') as string}
                  onClick={() => setEditing({ rule, index: index() })}
                >
                  <Pencil class={iconClass} />
                </Button>
                <Button size="xs" variant="danger-ghost" title={t('fileDelete') as string} onClick={() => remove(index())}>
                  <Trash2 class={iconClass} />
                </Button>
              </div>
            </div>
          )}
        </For>
      </div>
      <Show when={editing()} keyed>
        {(value) => (
          <RuleEditor
            rule={value.rule}
            index={value.index}
            rules={draft()}
            onClose={() => setEditing(null)}
            onApply={apply}
          />
        )}
      </Show>
      <SavePanel
        dirty={dirty()}
        saving={saving()}
        onSave={() => void save()}
        onDiscard={discard}
        message={saveError() ? <span class="text-[var(--color-danger)]">{saveError()}</span> : undefined}
      />
    </TabShell>
  );
};
