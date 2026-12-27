import type { Rule, RuleAction, ScheduleItem, ScheduleState } from '../api/automation';

/* Firmware limits mirrored for early feedback; the device remains authoritative. */
export const SCHEDULE_ID_MAX_BYTES = 63;
export const SCHEDULE_TEXT_MAX_BYTES = 255;
export const SCHEDULE_PAYLOAD_MAX_BYTES = 511;
export const RULE_ID_MAX_BYTES = 63;
export const RULE_FIELD_MAX_BYTES = 95;
export const RULE_DESCRIPTION_MAX_BYTES = 159;
export const RULE_ACK_MAX_BYTES = 255;
export const RULE_MAX_ACTIONS = 8;
export const RULE_MAX_COUNT = 32;
export const SCRIPT_TIMEOUT_MAX_MS = 30000;
export const TASK_ID_PATTERN = /^[a-z0-9_-]{1,56}$/;
/** Rules whose removal breaks IM -> Agent -> IM delivery. */
export const CORE_RULE_IDS = ['im_any_message_agent', 'agent_out_message'];
/** Device clocks before 2024-01-01T00:00:00Z are treated as not yet synchronized. */
const CLOCK_VALID_AFTER_MS = 1704067200000;
const SCHEDULE_FIELD_LIMITS = [
  ['event_type', 31],
  ['event_key', 95],
  ['source_channel', 15],
  ['chat_id', 95],
  ['content_type', 23],
] as const;
const MATCH_KEYS = ['event_type', 'event_key', 'source', 'channel', 'chat_id', 'content_type'] as const;
const ASCII_SPACE = /^[\t\n\v\f\r ]$/;
const CRON_RANGES: readonly [number, number][] = [
  [0, 59],
  [0, 23],
  [1, 31],
  [1, 12],
  [0, 7],
];
const CRON_FIELD_COUNT = 5;
const CRON_EXPR_MAX_BYTES = 63;
const CRON_FIELD_CHARS = /^[0-9A-Za-z*,/-]+$/;
const DAYS_PER_WEEK = 7;
const CRON_MACROS: Record<string, string> = {
  '@yearly': '0 0 1 1 *',
  '@annually': '0 0 1 1 *',
  '@monthly': '0 0 1 * *',
  '@weekly': '0 0 * * 0',
  '@daily': '0 0 * * *',
  '@midnight': '0 0 * * *',
  '@hourly': '0 * * * *',
};

export type AutomationIssue =
  | 'autoIssueIdRequired'
  | 'autoIssueIdTooLong'
  | 'autoIssueIdDuplicate'
  | 'autoIssueTaskId'
  | 'autoIssueStartRequired'
  | 'autoIssueIntervalInvalid'
  | 'autoIssueCronInvalid'
  | 'autoIssueEndBeforeStart'
  | 'autoIssueMaxRunsInvalid'
  | 'autoIssueFieldTooLong'
  | 'autoIssuePayloadInvalid'
  | 'autoIssueTextRequired'
  | 'autoIssueTargetRequired'
  | 'autoIssueScriptPath'
  | 'autoIssueJsonObject'
  | 'autoIssueActionsCount'
  | 'autoIssueActionField'
  | 'autoIssueTimeoutInvalid';

export const byteLength = (text: string) => new TextEncoder().encode(text).length;
/** Rules and schedules are plain JSON; avoids structuredClone, which older embedded browsers lack. */
export const cloneJson = <T>(value: T): T => JSON.parse(JSON.stringify(value)) as T;

/* ── Time helpers ───────────────────────────────────────────────────── */

export const epochOrNull = (ms: string | undefined) => {
  const value = Number(ms);
  return Number.isFinite(value) && value > 0 ? value : null;
};
export const clockSynced = (nowMs: string | undefined) => (epochOrNull(nowMs) ?? 0) >= CLOCK_VALID_AFTER_MS;

const pad = (value: number) => String(value).padStart(2, '0');

/** Epoch milliseconds to a `datetime-local` value in the browser time zone. */
export function toLocalInput(ms: string): string {
  const value = epochOrNull(ms);
  if (value === null) return '';
  const d = new Date(value);
  return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}T${pad(d.getHours())}:${pad(d.getMinutes())}`;
}

export function fromLocalInput(value: string): string {
  if (!value) return '0';
  const ms = new Date(value).getTime();
  return Number.isFinite(ms) && ms > 0 ? String(ms) : '0';
}

export const INTERVAL_UNITS = [
  { id: 'second', ms: 1000 },
  { id: 'minute', ms: 60000 },
  { id: 'hour', ms: 3600000 },
  { id: 'day', ms: 86400000 },
] as const;
export type IntervalUnit = (typeof INTERVAL_UNITS)[number]['id'];

/** Picks the largest unit that represents the interval exactly. */
export function splitInterval(ms: string): { value: number; unit: IntervalUnit } {
  const total = Number(ms) > 0 ? Number(ms) : 60000;
  for (const unit of [...INTERVAL_UNITS].reverse()) {
    if (total % unit.ms === 0) return { value: total / unit.ms, unit: unit.id };
  }
  return { value: total / 1000, unit: 'second' };
}

export const intervalMs = (value: number, unit: IntervalUnit) =>
  String(Math.round(value * (INTERVAL_UNITS.find((item) => item.id === unit)?.ms ?? 1000)));

/* ── Cron ───────────────────────────────────────────────────────────── */

const cronFields = (expr: string): string[] | null => {
  const text = expr.trim();
  const fields = (CRON_MACROS[text.toLowerCase()] ?? text).split(/[ \t]+/);
  return fields.length === CRON_FIELD_COUNT && fields.every((field) => CRON_FIELD_CHARS.test(field)) ? fields : null;
};

/** Shape check only (five fields or a macro); the firmware validates the full Vixie/cronie syntax on save. */
export function cronValid(expr: string): boolean {
  return byteLength(expr) <= CRON_EXPR_MAX_BYTES && cronFields(expr) !== null;
}

export type CronDescription =
  | { kind: 'every_minute' }
  | { kind: 'every_n_minutes'; n: number }
  | { kind: 'hourly'; minute: number }
  | { kind: 'every_n_hours'; n: number; minute: number }
  | { kind: 'daily'; time: string }
  | { kind: 'weekly'; weekday: number; time: string }
  | { kind: 'monthly'; day: number; time: string }
  | { kind: 'custom' };

export function describeCron(expr: string): CronDescription {
  const fields = cronValid(expr) ? cronFields(expr) : null;
  if (!fields) return { kind: 'custom' };
  const [minute, hour, day, month, weekday] = fields as [string, string, string, string, string];
  const inRange = (value: number, index: number) => value >= CRON_RANGES[index]![0] && value <= CRON_RANGES[index]![1];
  const isInt = (field: string, index: number) => /^\d+$/.test(field) && inRange(Number(field), index);
  const step = (field: string, index: number) => {
    const n = Number(/^\*\/(\d+)$/.exec(field)?.[1]);
    const [min, max] = CRON_RANGES[index]!;
    return n > 0 && n <= max - min + 1 ? n : 0;
  };
  if (month !== '*') return { kind: 'custom' };
  const time = isInt(minute, 0) && isInt(hour, 1) ? `${pad(Number(hour))}:${pad(Number(minute))}` : '';
  if (day === '*' && weekday === '*') {
    if (minute === '*' && hour === '*') return { kind: 'every_minute' };
    if (step(minute, 0) && hour === '*') return { kind: 'every_n_minutes', n: step(minute, 0) };
    if (isInt(minute, 0) && hour === '*') return { kind: 'hourly', minute: Number(minute) };
    if (isInt(minute, 0) && step(hour, 1)) return { kind: 'every_n_hours', n: step(hour, 1), minute: Number(minute) };
    if (time) return { kind: 'daily', time };
  }
  if (time && day === '*' && isInt(weekday, 4)) return { kind: 'weekly', weekday: Number(weekday) % DAYS_PER_WEEK, time };
  if (time && isInt(day, 2) && weekday === '*') return { kind: 'monthly', day: Number(day), time };
  return { kind: 'custom' };
}

/* ── Schedules ──────────────────────────────────────────────────────── */

export function blankSchedule(): ScheduleItem {
  return {
    id: '',
    enabled: true,
    kind: 'cron',
    start_at_ms: '0',
    end_at_ms: '0',
    interval_ms: '60000',
    cron_expr: '0 9 * * *',
    event_type: 'schedule',
    event_key: '',
    source_channel: 'time',
    chat_id: '',
    content_type: 'trigger',
    session_policy: 'trigger',
    text: '',
    payload_json: '{}',
    max_runs: 0,
  };
}

/** Definition fields only, with fields irrelevant to the kind reset. */
export function scheduleDefinition(item: ScheduleItem | ScheduleState): ScheduleItem {
  const out: ScheduleItem = {
    id: item.id,
    enabled: item.enabled,
    kind: item.kind,
    start_at_ms: item.start_at_ms || '0',
    end_at_ms: item.end_at_ms || '0',
    interval_ms: item.interval_ms || '0',
    cron_expr: item.cron_expr,
    event_type: item.event_type,
    event_key: item.event_key,
    source_channel: item.source_channel,
    chat_id: item.chat_id,
    content_type: item.content_type,
    session_policy: item.session_policy,
    text: item.text,
    payload_json: item.payload_json || '{}',
    max_runs: item.max_runs,
  };
  if (out.kind !== 'cron') out.cron_expr = '';
  if (out.kind !== 'interval') out.interval_ms = '0';
  if (out.kind === 'cron') out.start_at_ms = '0';
  return out;
}

function jsonValid(text: string): boolean {
  try {
    JSON.parse(text);
    return true;
  } catch {
    return false;
  }
}

export function validateSchedule(item: ScheduleItem): AutomationIssue | null {
  if (!item.id) return 'autoIssueIdRequired';
  if (byteLength(item.id) > SCHEDULE_ID_MAX_BYTES) return 'autoIssueIdTooLong';
  const start = epochOrNull(item.start_at_ms);
  const end = epochOrNull(item.end_at_ms);
  if (item.kind === 'once' && start === null) return 'autoIssueStartRequired';
  if (item.kind === 'interval' && !(Number.isInteger(Number(item.interval_ms)) && Number(item.interval_ms) > 0))
    return 'autoIssueIntervalInvalid';
  if (item.kind === 'cron' && !cronValid(item.cron_expr)) return 'autoIssueCronInvalid';
  if (end !== null && start !== null && end < start) return 'autoIssueEndBeforeStart';
  if (!Number.isInteger(item.max_runs) || item.max_runs < 0) return 'autoIssueMaxRunsInvalid';
  if (byteLength(item.text) > SCHEDULE_TEXT_MAX_BYTES) return 'autoIssueFieldTooLong';
  for (const [field, limit] of SCHEDULE_FIELD_LIMITS) if (byteLength(item[field]) > limit) return 'autoIssueFieldTooLong';
  if (!jsonValid(item.payload_json || '{}')) return 'autoIssuePayloadInvalid';
  if (byteLength(item.payload_json) > SCHEDULE_PAYLOAD_MAX_BYTES) return 'autoIssueFieldTooLong';
  return null;
}

/* ── Schedule -> rule linkage (mirrors router_rule_matches) ─────────── */

type RoutedEvent = Record<(typeof MATCH_KEYS)[number], string> & { text: string };

export function scheduleEvent(item: ScheduleItem): RoutedEvent {
  const eventType = item.event_type || 'schedule';
  return {
    event_type: eventType,
    // The router keys message events by "text", other events by message_id (the schedule event_key).
    event_key: eventType === 'message' ? 'text' : item.event_key || item.id,
    source: 'scheduler',
    channel: item.source_channel || 'time',
    chat_id: item.chat_id,
    content_type: item.content_type || 'trigger',
    text: item.text,
  };
}

export function ruleMatches(rule: Rule, event: RoutedEvent): boolean {
  if (rule.enabled === false) return false;
  const match = rule.match ?? {};
  if (MATCH_KEYS.some((key) => match[key] && match[key] !== event[key])) return false;
  const expected = match.text;
  if (!expected) return true;
  if (match.text_match_rule !== 'prefix') return expected === event.text;
  const text = event.text.replace(/^[\t\n\v\f\r ]+/, '');
  if (!text.startsWith(expected)) return false;
  const next = text.charAt(expected.length);
  return next === '' || ASCII_SPACE.test(next);
}

const endsProcessing = (rule: Rule) => !!rule.consume_on_match || rule.actions.some((action) => action.type === 'drop');

/** Ordered rules that a fire of this schedule executes. */
export function routedRules(rules: Rule[], item: ScheduleItem): Rule[] {
  const event = scheduleEvent(item);
  const out: Rule[] = [];
  for (const rule of rules) {
    if (!ruleMatches(rule, event)) continue;
    out.push(rule);
    if (endsProcessing(rule)) break;
  }
  return out;
}

/** Rules that only this schedule's event key can reach; candidates for cascade deletion. */
export function dedicatedRuleIds(rules: Rule[], item: ScheduleItem): string[] {
  const event = scheduleEvent(item);
  if (event.event_type === 'message') return [];
  return rules
    .filter((rule) => rule.match?.event_type === event.event_type && rule.match?.event_key === event.event_key)
    .map((rule) => rule.id);
}

/** Map rule id -> schedule ids routed to it. */
export function schedulesByRule(rules: Rule[], schedules: ScheduleItem[]): Map<string, string[]> {
  const out = new Map<string, string[]>();
  for (const schedule of schedules) {
    for (const rule of routedRules(rules, schedule)) out.set(rule.id, [...(out.get(rule.id) ?? []), schedule.id]);
  }
  return out;
}

/* ── Rules ──────────────────────────────────────────────────────────── */

const REQUIRED_INPUTS: Record<RuleAction['type'], string[]> = {
  agent_input: ['text'],
  im_send: ['message'],
  run_script: ['path'],
  emit_event: ['source', 'event_type'],
  app_command: ['app_id', 'command'],
  drop: [],
};

export function blankAction(type: RuleAction['type']): RuleAction {
  const inputs: Record<RuleAction['type'], Record<string, unknown> | undefined> = {
    agent_input: { text: '{{event.text}}' },
    im_send: { message: '' },
    run_script: { path: '', args: {} },
    emit_event: { source: 'router', event_type: '' },
    app_command: { app_id: '', command: '', payload: {} },
    drop: undefined,
  };
  const input = inputs[type];
  return input ? { type, input } : { type };
}

export function blankRule(): Rule {
  return { id: '', enabled: true, consume_on_match: false, match: {}, actions: [blankAction('agent_input')] };
}

const isBlank = (value: unknown) => value === undefined || value === '';

/** Drops empty optional strings so the router sees omitted fields, not empty IDs or targets. */
export function cleanRule(rule: Rule): Rule {
  const out: Rule = { ...rule, actions: rule.actions.map((action) => cleanAction(action)) };
  if (isBlank(out.description)) delete out.description;
  if (isBlank(out.ack)) delete out.ack;
  const match = Object.fromEntries(Object.entries(rule.match ?? {}).filter(([, value]) => !isBlank(value)));
  if (!match.text) delete match.text_match_rule;
  if (Object.keys(match).length) out.match = match;
  else delete out.match;
  if (out.vars && !Object.keys(out.vars).length) delete out.vars;
  return out;
}

function cleanAction(action: RuleAction): RuleAction {
  const out: RuleAction = { type: action.type };
  if (action.fail_open) out.fail_open = true;
  if (action.type !== 'drop' && action.input)
    out.input = Object.fromEntries(Object.entries(action.input).filter(([, value]) => !isBlank(value)));
  return out;
}

export function validateRule(rule: Rule, rules: Rule[], index: number): AutomationIssue | null {
  if (!rule.id) return 'autoIssueIdRequired';
  if (byteLength(rule.id) > RULE_ID_MAX_BYTES) return 'autoIssueIdTooLong';
  if (rules.some((other, position) => position !== index && other.id === rule.id)) return 'autoIssueIdDuplicate';
  if (byteLength(rule.description ?? '') > RULE_DESCRIPTION_MAX_BYTES) return 'autoIssueFieldTooLong';
  if (byteLength(rule.ack ?? '') > RULE_ACK_MAX_BYTES) return 'autoIssueFieldTooLong';
  for (const value of Object.values(rule.match ?? {}))
    if (typeof value === 'string' && byteLength(value) > RULE_FIELD_MAX_BYTES) return 'autoIssueFieldTooLong';
  if (!rule.actions.length || rule.actions.length > RULE_MAX_ACTIONS) return 'autoIssueActionsCount';
  for (const action of rule.actions) {
    const input = action.input ?? {};
    if (REQUIRED_INPUTS[action.type].some((key) => typeof input[key] !== 'string' || !input[key])) return 'autoIssueActionField';
    const timeout = input.timeout_ms;
    if (timeout !== undefined && !(Number.isInteger(timeout) && (timeout as number) >= 1 && (timeout as number) <= SCRIPT_TIMEOUT_MAX_MS))
      return 'autoIssueTimeoutInvalid';
  }
  return null;
}

export function moveItem<T>(list: T[], from: number, to: number): T[] {
  if (to < 0 || to >= list.length || from === to) return list;
  const next = [...list];
  const [item] = next.splice(from, 1);
  next.splice(to, 0, item!);
  return next;
}

/* ── Quick task wizard ──────────────────────────────────────────────── */

export type TaskMode = 'wake_agent' | 'send_message' | 'run_script';
export type TaskDraft = {
  mode: TaskMode;
  schedule: ScheduleItem;
  text: string;
  channel: string;
  chat_id: string;
  script_path: string;
  script_args: string;
};

export function blankTask(): TaskDraft {
  return { mode: 'send_message', schedule: blankSchedule(), text: '', channel: '', chat_id: '', script_path: '', script_args: '{}' };
}

function parseObject(text: string): Record<string, unknown> | null {
  try {
    const value: unknown = JSON.parse(text || '{}');
    return value && typeof value === 'object' && !Array.isArray(value) ? (value as Record<string, unknown>) : null;
  } catch {
    return null;
  }
}

export const taskRuleId = (draft: TaskDraft) =>
  draft.mode === 'send_message' ? `${draft.schedule.id}_notify` : draft.mode === 'run_script' ? `${draft.schedule.id}_run` : '';

export function validateTask(draft: TaskDraft): AutomationIssue | null {
  if (!TASK_ID_PATTERN.test(draft.schedule.id)) return 'autoIssueTaskId';
  if (draft.mode !== 'run_script' && !draft.text.trim()) return 'autoIssueTextRequired';
  if (draft.mode !== 'run_script' && (!draft.channel || !draft.chat_id)) return 'autoIssueTargetRequired';
  if (draft.mode === 'run_script') {
    const path = draft.script_path;
    if (!path.startsWith('/') || path.includes('..') || !path.endsWith('.lua')) return 'autoIssueScriptPath';
    if (!parseObject(draft.script_args)) return 'autoIssueJsonObject';
  }
  return validateSchedule(buildTask(draft).schedule);
}

/** Composes one schedule and, unless the Agent is woken through the IM rule, one dedicated rule. */
export function buildTask(draft: TaskDraft): { schedule: ScheduleItem; rule?: Rule } {
  const id = draft.schedule.id;
  const base: ScheduleItem = {
    ...draft.schedule,
    event_type: 'schedule',
    event_key: id,
    source_channel: 'time',
    chat_id: '',
    content_type: 'trigger',
    session_policy: 'trigger',
    text: draft.text || id,
    payload_json: '{}',
  };
  if (draft.mode === 'wake_agent') {
    // Emits an IM-style message so the existing message -> agent rule keeps the chat session.
    const schedule = scheduleDefinition({
      ...base,
      event_type: 'message',
      event_key: 'text',
      source_channel: draft.channel,
      chat_id: draft.chat_id,
      content_type: 'text',
      session_policy: 'chat',
    });
    return { schedule };
  }
  const match = { event_type: 'schedule', event_key: id };
  const action: RuleAction =
    draft.mode === 'send_message'
      ? { type: 'im_send', input: { channel: draft.channel, chat_id: draft.chat_id, message: draft.text } }
      : { type: 'run_script', input: { path: draft.script_path, args: parseObject(draft.script_args) ?? {} } };
  const rule: Rule = {
    id: taskRuleId(draft),
    description: `${draft.mode === 'send_message' ? 'Send a fixed IM message' : 'Run a Lua script'} for scheduled task ${id}.`,
    enabled: true,
    consume_on_match: true,
    match,
    actions: [action],
  };
  return { schedule: scheduleDefinition(base), rule };
}

/* ── Errors ─────────────────────────────────────────────────────────── */

export type AutomationErrorKey =
  | 'autoErrRevisionConflict'
  | 'autoErrScheduleConflict'
  | 'autoErrSchedulerDisabled'
  | 'autoErrInvalid'
  | 'autoErrTooLarge'
  | 'autoErrNotFound'
  | 'autoErrBusy'
  | 'autoErrRulesUnavailable'
  | 'autoErrStorage';

const ERROR_KEYS: Record<string, AutomationErrorKey> = {
  revision_conflict: 'autoErrRevisionConflict',
  schedule_conflict: 'autoErrScheduleConflict',
  scheduler_disabled: 'autoErrSchedulerDisabled',
  invalid_request: 'autoErrInvalid',
  too_large: 'autoErrTooLarge',
  not_found: 'autoErrNotFound',
  busy_or_full: 'autoErrBusy',
  rules_unavailable: 'autoErrRulesUnavailable',
  storage_error: 'autoErrStorage',
};

/** Maps a device error code (ApiError message) to a translation key; null for unknown text. */
export const automationErrorKey = (code: string): AutomationErrorKey | null => ERROR_KEYS[code] ?? null;
