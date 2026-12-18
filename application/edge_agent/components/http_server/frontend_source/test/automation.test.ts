import { test } from 'node:test';
import assert from 'node:assert/strict';
import type { Rule, ScheduleItem } from '../src/api/automation.ts';
import {
  blankSchedule,
  blankTask,
  buildTask,
  cleanRule,
  cronValid,
  dedicatedRuleIds,
  describeCron,
  routedRules,
  schedulesByRule,
  validateRule,
  validateTask,
} from '../src/state/automation.ts';

const schedule = (fields: Partial<ScheduleItem>): ScheduleItem => ({ ...blankSchedule(), id: 'job', cron_expr: '0 9 * * *', ...fields });
const rule = (id: string, match: Rule['match'], fields: Partial<Rule> = {}): Rule => ({
  id,
  enabled: true,
  match,
  actions: [{ type: 'im_send', input: { message: 'hi' } }],
  ...fields,
});

test('cron validation checks shape and leaves syntax to the firmware', () => {
  assert.ok(cronValid('*/5 * * * *'));
  assert.ok(cronValid('30 8 * * 1-5'));
  assert.ok(cronValid('0,30 9-17/2 * jan,JUL mon-fri'));
  assert.ok(cronValid(' @HOURLY '));
  assert.ok(!cronValid('0 9 * *'));
  assert.ok(!cronValid('0 9 * * * *'));
  assert.ok(!cronValid('@reboot'));
  assert.ok(!cronValid('0 9 * * 1;reboot'));
});

test('common cron shapes get a readable description', () => {
  assert.deepEqual(describeCron('* * * * *'), { kind: 'every_minute' });
  assert.deepEqual(describeCron('*/15 * * * *'), { kind: 'every_n_minutes', n: 15 });
  assert.deepEqual(describeCron('5 */2 * * *'), { kind: 'every_n_hours', n: 2, minute: 5 });
  assert.deepEqual(describeCron('0 9 * * *'), { kind: 'daily', time: '09:00' });
  assert.deepEqual(describeCron('30 18 * * 5'), { kind: 'weekly', weekday: 5, time: '18:30' });
  assert.deepEqual(describeCron('0 9 1 * *'), { kind: 'monthly', day: 1, time: '09:00' });
  assert.deepEqual(describeCron('0 9 * 3 *'), { kind: 'custom' });
  assert.deepEqual(describeCron('@daily'), { kind: 'daily', time: '00:00' });
  assert.deepEqual(describeCron('0 9 * * 7'), { kind: 'weekly', weekday: 0, time: '09:00' });
  assert.deepEqual(describeCron('60 9 * * *'), { kind: 'custom' });
  assert.deepEqual(describeCron('*/0 * * * *'), { kind: 'custom' });
});

test('schedule linkage follows router order, matching and consume semantics', () => {
  const rules = [
    rule('disabled', { event_type: 'schedule', event_key: 'job' }, { enabled: false }),
    rule('other', { event_type: 'schedule', event_key: 'other' }),
    rule('dedicated', { event_type: 'schedule', event_key: 'job' }, { consume_on_match: true }),
    rule('catch_all', { source: 'scheduler' }),
  ];
  assert.deepEqual(routedRules(rules, schedule({})).map((item) => item.id), ['dedicated']);
  assert.deepEqual(dedicatedRuleIds(rules, schedule({})), ['disabled', 'dedicated']);
  assert.deepEqual(routedRules(rules, schedule({ id: 'lonely' })).map((item) => item.id), ['catch_all']);
  assert.deepEqual(schedulesByRule(rules, [schedule({}), schedule({ id: 'lonely' })]).get('catch_all'), ['lonely']);
});

test('message schedules match IM rules by text key and prefix word boundary', () => {
  const im = rule('im', { event_type: 'message', event_key: 'text', text: '/report', text_match_rule: 'prefix' });
  const message = (text: string) => schedule({ event_type: 'message', text, source_channel: 'feishu', chat_id: 'c1' });
  assert.equal(routedRules([im], message('  /report daily')).length, 1);
  assert.equal(routedRules([im], message('/reports')).length, 0);
  assert.deepEqual(dedicatedRuleIds([im], message('/report')), []);
});

test('cleanRule drops empty optional fields and validateRule enforces action inputs', () => {
  const cleaned = cleanRule({
    id: 'r1',
    description: '',
    ack: '',
    vars: {},
    match: { event_type: 'schedule', text: '', text_match_rule: 'prefix', chat_id: '' },
    actions: [
      { type: 'im_send', input: { message: 'hello', channel: '', chat_id: '' } },
      { type: 'drop', input: { stale: true } },
    ],
  });
  assert.deepEqual(cleaned, {
    id: 'r1',
    match: { event_type: 'schedule' },
    actions: [{ type: 'im_send', input: { message: 'hello' } }, { type: 'drop' }],
  });
  assert.equal(validateRule(cleaned, [cleaned], 0), null);
  assert.equal(validateRule(cleaned, [cleaned, cleaned], 1), 'autoIssueIdDuplicate');
  assert.equal(validateRule({ ...cleaned, actions: [{ type: 'run_script', input: { path: '' } }] }, [], -1), 'autoIssueActionField');
  assert.equal(
    validateRule({ ...cleaned, actions: [{ type: 'run_script', input: { path: '/a.lua', timeout_ms: 40000 } }] }, [], -1),
    'autoIssueTimeoutInvalid',
  );
  assert.equal(validateRule({ ...cleaned, actions: [] }, [], -1), 'autoIssueActionsCount');
});

test('wizard builds a dedicated rule for messages and reuses the IM route for the Agent', () => {
  const base = { ...blankTask(), channel: 'feishu', chat_id: 'c1', text: 'Good morning' };
  base.schedule = schedule({ id: 'morning' });

  const send = buildTask({ ...base, mode: 'send_message' });
  assert.equal(send.rule?.id, 'morning_notify');
  assert.deepEqual(routedRules([send.rule!], send.schedule).map((item) => item.id), ['morning_notify']);
  assert.deepEqual(send.rule?.actions[0], { type: 'im_send', input: { channel: 'feishu', chat_id: 'c1', message: 'Good morning' } });

  const wake = buildTask({ ...base, mode: 'wake_agent' });
  assert.equal(wake.rule, undefined);
  assert.equal(wake.schedule.event_type, 'message');
  assert.equal(wake.schedule.source_channel, 'feishu');
  const imRule = rule('im_any_message_agent', { event_type: 'message', event_key: 'text' });
  assert.equal(routedRules([imRule], wake.schedule).length, 1);

  assert.equal(validateTask({ ...base, mode: 'run_script', script_path: 'relative.lua' }), 'autoIssueScriptPath');
  assert.equal(validateTask({ ...base, mode: 'run_script', script_path: '/fatfs/scripts/a.lua', script_args: '[]' }), 'autoIssueJsonObject');
  assert.equal(validateTask({ ...base, schedule: schedule({ id: 'Bad ID' }) }), 'autoIssueTaskId');
  assert.equal(validateTask({ ...base, mode: 'send_message' }), null);
});
