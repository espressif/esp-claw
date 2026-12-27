import { request } from './client';

export type ScheduleKind = 'once' | 'interval' | 'cron';
export type ScheduleStatus = 'scheduled' | 'paused' | 'running' | 'completed' | 'error' | 'disabled';
export type ScheduleAction = 'enable' | 'disable' | 'pause' | 'resume' | 'trigger';
export type SessionPolicy = 'trigger' | 'chat' | 'global' | 'ephemeral' | 'nosave';

/** Persisted scheduler definition. Millisecond epochs are decimal strings. */
export type ScheduleItem = {
  id: string;
  enabled: boolean;
  kind: ScheduleKind;
  start_at_ms: string;
  end_at_ms: string;
  interval_ms: string;
  cron_expr: string;
  event_type: string;
  event_key: string;
  source_channel: string;
  chat_id: string;
  content_type: string;
  session_policy: SessionPolicy;
  text: string;
  payload_json: string;
  max_runs: number;
};

export type ScheduleState = ScheduleItem & {
  status: ScheduleStatus;
  next_fire_ms: string;
  last_fire_ms: string;
  last_success_ms: string;
  run_count: number;
  missed_count: number;
  last_error_code: number;
};

export type ScheduleList = { enabled: boolean; now_ms: string; items: ScheduleState[] };

export const RULE_MATCH_FIELDS = [
  'event_type',
  'event_key',
  'source',
  'channel',
  'chat_id',
  'content_type',
  'text',
] as const;
export type RuleMatchField = (typeof RULE_MATCH_FIELDS)[number];
export type TextMatchRule = 'exact' | 'prefix';
export type RuleMatch = Partial<Record<RuleMatchField, string>> & { text_match_rule?: TextMatchRule };

export const RULE_ACTION_TYPES = [
  'agent_input',
  'im_send',
  'run_script',
  'emit_event',
  'app_command',
  'drop',
] as const;
export type RuleActionType = (typeof RULE_ACTION_TYPES)[number];
export type RuleAction = { type: RuleActionType; input?: Record<string, unknown>; fail_open?: boolean };

export type Rule = {
  id: string;
  description?: string;
  enabled?: boolean;
  consume_on_match?: boolean;
  ack?: string;
  vars?: Record<string, unknown>;
  match?: RuleMatch;
  actions: RuleAction[];
};

export type RulesDocument = { revision: string; rules: Rule[] };

const TIMEOUT_MS = 10000;
const RULES_URL = '/api/automation/rules';
const SCHEDULES_URL = '/api/automation/schedules';

const withJson = (method: string, body: unknown): RequestInit => ({
  method,
  headers: { 'Content-Type': 'application/json' },
  body: JSON.stringify(body),
  signal: AbortSignal.timeout(TIMEOUT_MS),
});
const scheduleUrl = (id: string) => `${SCHEDULES_URL}/${encodeURIComponent(id)}`;

export function fetchRules() {
  return request<RulesDocument>(RULES_URL, { signal: AbortSignal.timeout(TIMEOUT_MS) }, 'Failed to load rules');
}

/** Compare-and-swap replacement of the ordered rule document. */
export function saveRules(rules: Rule[], revision: string) {
  return request<{ revision: string }>(
    `${RULES_URL}?revision=${encodeURIComponent(revision)}`,
    withJson('PUT', rules),
    'Failed to save rules',
  );
}

/** Removes rules by id against the latest revision; no-op when none of them exist. */
export async function removeRules(ids: string[]) {
  const doc = await fetchRules();
  const rules = doc.rules.filter((rule) => !ids.includes(rule.id));
  if (rules.length !== doc.rules.length) await saveRules(rules, doc.revision);
}

export function fetchSchedules() {
  return request<ScheduleList>(SCHEDULES_URL, { signal: AbortSignal.timeout(TIMEOUT_MS) }, 'Failed to load schedules');
}

export function createSchedule(item: ScheduleItem) {
  return request<{ ok: boolean }>(SCHEDULES_URL, withJson('POST', item), 'Failed to create schedule');
}

export function updateSchedule(item: ScheduleItem) {
  return request<{ ok: boolean }>(scheduleUrl(item.id), withJson('PUT', item), 'Failed to update schedule');
}

export function deleteSchedule(id: string) {
  return request<{ ok: boolean }>(
    scheduleUrl(id),
    { method: 'DELETE', signal: AbortSignal.timeout(TIMEOUT_MS) },
    'Failed to delete schedule',
  );
}

export function runScheduleAction(id: string, action: ScheduleAction) {
  return request<{ ok: boolean }>(
    `${scheduleUrl(id)}/${action}`,
    { method: 'POST', signal: AbortSignal.timeout(TIMEOUT_MS) },
    'Failed to update schedule',
  );
}
