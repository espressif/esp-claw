import { ApiError } from '../../api/client';
import type { RuleAction, RuleActionType, ScheduleItem, ScheduleStatus } from '../../api/automation';
import { t, tf, type TKey } from '../../i18n';
import { automationErrorKey, describeCron, epochOrNull, splitInterval, type IntervalUnit } from '../../state/automation';

const WEEKDAY_KEYS: TKey[] = [
  'autoWeekday0',
  'autoWeekday1',
  'autoWeekday2',
  'autoWeekday3',
  'autoWeekday4',
  'autoWeekday5',
  'autoWeekday6',
];
export const UNIT_KEYS: Record<IntervalUnit, TKey> = {
  second: 'autoUnitSecond',
  minute: 'autoUnitMinute',
  hour: 'autoUnitHour',
  day: 'autoUnitDay',
};
export const STATUS_KEYS: Record<ScheduleStatus, TKey> = {
  scheduled: 'autoStatusScheduled',
  paused: 'autoStatusPaused',
  running: 'autoStatusRunning',
  completed: 'autoStatusCompleted',
  error: 'autoStatusError',
  disabled: 'autoStatusDisabled',
};
export const ACTION_KEYS: Record<RuleActionType, TKey> = {
  agent_input: 'autoActionAgentInput',
  im_send: 'autoActionImSend',
  run_script: 'autoActionRunScript',
  emit_event: 'autoActionEmitEvent',
  app_command: 'autoActionAppCommand',
  drop: 'autoActionDrop',
};
/* esp_err_t values reported by the scheduler result bridge. */
const ERROR_CODE_KEYS: Record<number, TKey> = {
  0x103: 'autoErrCodeInvalidState',
  0x105: 'autoErrCodeNoRoute',
  0x107: 'autoErrCodeTimeout',
};

export function formatTime(ms: string): string {
  const value = epochOrNull(ms);
  return value === null ? '—' : new Date(value).toLocaleString();
}

export function cronSummary(expr: string): string {
  const d = describeCron(expr);
  switch (d.kind) {
    case 'every_minute':
      return t('autoCronEveryMinute') as string;
    case 'every_n_minutes':
      return tf('autoCronEveryNMinutes', { n: d.n });
    case 'hourly':
      return tf('autoCronHourly', { minute: d.minute });
    case 'every_n_hours':
      return tf('autoCronEveryNHours', { n: d.n, minute: d.minute });
    case 'daily':
      return tf('autoCronDaily', { time: d.time });
    case 'weekly':
      return tf('autoCronWeekly', { weekday: t(WEEKDAY_KEYS[d.weekday]!) as string, time: d.time });
    case 'monthly':
      return tf('autoCronMonthly', { day: d.day, time: d.time });
    default:
      return tf('autoCronCustom', { expr });
  }
}

export function scheduleSummary(item: ScheduleItem): string {
  if (item.kind === 'once') return tf('autoSummaryOnce', { time: formatTime(item.start_at_ms) });
  if (item.kind === 'interval') {
    const { value, unit } = splitInterval(item.interval_ms);
    return tf('autoSummaryInterval', { value, unit: t(UNIT_KEYS[unit]) as string });
  }
  return cronSummary(item.cron_expr);
}

export function errorCodeText(code: number): string {
  const hex = `0x${(code >>> 0).toString(16)}`;
  const key = ERROR_CODE_KEYS[code];
  return key ? `${t(key)} (${hex})` : hex;
}

export function actionSummary(action: RuleAction): string {
  const input = action.input ?? {};
  const text = (key: string) => (typeof input[key] === 'string' ? (input[key] as string) : '');
  const details: Record<RuleActionType, string> = {
    agent_input: text('text'),
    im_send: [text('channel') && `${text('channel')}:${text('chat_id')}`, text('message')].filter(Boolean).join(' ← '),
    run_script: text('path'),
    emit_event: [text('source'), text('event_type')].filter(Boolean).join('/'),
    app_command: [text('app_id'), text('command')].filter(Boolean).join('.'),
    drop: '',
  };
  const label = t(ACTION_KEYS[action.type]) as string;
  return details[action.type] ? `${label}: ${details[action.type]}` : label;
}

export function automationErrorText(err: unknown): string {
  const message = (err as Error)?.message ?? String(err);
  const key = err instanceof ApiError ? automationErrorKey(message) : null;
  return key ? (t(key) as string) : message;
}
