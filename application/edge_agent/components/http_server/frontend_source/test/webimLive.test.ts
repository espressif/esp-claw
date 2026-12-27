import { test } from 'node:test';
import assert from 'node:assert/strict';
import { interruptLive, liveLayout, newLiveTurn, reduceLive, type AgentEvent } from '../src/state/webimLive.ts';

const event = (kind: AgentEvent['kind'], fields: Partial<AgentEvent> = {}): AgentEvent => ({ type: 'agent.event', session: 'web', turn_id: 1, timestamp_ms: 100, kind, ...fields });
const start = () => newLiveTurn(event('turn.started'), 2);

test('streamed explanation moves into the process and committed answers appear once', () => {
  let turn = start();
  turn = reduceLive(turn, event('output.delta', { text: 'Checking ' }));
  turn = reduceLive(turn, event('output.delta', { text: 'files' }));
  turn = reduceLive(turn, event('output.end'));
  turn = reduceLive(turn, event('tool.started', { tool_call_id: 'one', tool_name: 'lua_exec' }));
  turn = reduceLive(turn, event('tool.finished', { tool_call_id: 'one', tool_name: 'lua_exec', ok: true, timestamp_ms: 350 }));
  turn = reduceLive(turn, event('iteration.started', { iteration_id: 1 }));
  turn = reduceLive(turn, event('output.delta', { text: 'Done' }));
  turn = reduceLive(turn, event('output.end'));
  turn = reduceLive(turn, event('turn.ended', { timestamp_ms: 500 }));
  assert.equal(turn.state, 'done');
  assert.equal(turn.open, false);
  assert.deepEqual(turn.items.filter(item => item.type === 'text').map(item => [item.text, item.process]), [['Checking files', true], ['Done', false]]);
  const layout = liveLayout([{ seq: 2, role: 'assistant', text: 'Done' }, { seq: 3, role: 'user', text: 'Check' }, { seq: 4, role: 'assistant', text: 'Checking files' }, { seq: 5, role: 'assistant', text: 'Done' }], [turn]);
  assert.deepEqual([...layout.hidden], [4, 5]);
  assert.equal(layout.anchors.get(3)?.[0]?.id, 1);
});

test('manual expansion survives completion and manual collapse survives later activity', () => {
  let turn = { ...start(), manual: true, open: false };
  turn = reduceLive(turn, event('tool.started', { tool_call_id: 'one' }));
  assert.equal(turn.open, false);
  turn = reduceLive({ ...turn, open: true }, event('turn.ended'));
  assert.equal(turn.open, true);
});

test('tool ids reused across iterations and denied tools retain independent states', () => {
  let turn = reduceLive(start(), event('tool.started', { tool_call_id: 'one' }));
  turn = reduceLive(turn, event('tool.finished', { tool_call_id: 'one', ok: false }));
  turn = reduceLive(turn, event('iteration.started', { iteration_id: 1 }));
  turn = reduceLive(turn, event('tool.started', { tool_call_id: 'one' }));
  turn = reduceLive(turn, event('tool.finished', { tool_call_id: 'denied', ok: false }));
  assert.deepEqual(turn.items.filter(item => item.type === 'tool').map(item => item.state), ['failed', 'running', 'failed']);
});

test('disconnect preserves partial text in the process without hiding full history', () => {
  let turn = reduceLive(start(), event('output.delta', { text: 'Partial' }));
  turn = interruptLive(turn);
  const layout = liveLayout([{ seq: 3, role: 'user', text: 'Check' }, { seq: 4, role: 'assistant', text: 'Partial and complete' }], [turn]);
  assert.equal(turn.state, 'interrupted');
  assert.equal(turn.items[0]?.type === 'text' && turn.items[0].process, true);
  assert.equal(layout.hidden.size, 0);
  assert.equal(liveLayout([{ seq: 4, role: 'assistant', text: 'Partial and complete' }], []).hidden.size, 0);
});

test('cancellation and background acceptance are distinct from successful completion', () => {
  let turn = reduceLive(start(), event('tool.started', { tool_call_id: 'one' }));
  turn = reduceLive(turn, event('tool.finished', { tool_call_id: 'one', ok: true, background: true }));
  turn = reduceLive(turn, event('turn.cancelled'));
  turn = reduceLive(turn, event('turn.ended'));
  assert.equal(turn.state, 'cancelled');
  assert.equal(turn.items[0]?.type === 'tool' && turn.items[0].state, 'background');
});

test('a later turn cannot claim a previous turn\'s identical assistant message', () => {
  let first = reduceLive(start(), event('output.delta', { text: 'OK' }));
  first = reduceLive(first, event('output.end'));
  let second = newLiveTurn(event('turn.started', { turn_id: 2 }), 4);
  second = reduceLive(second, event('output.delta', { text: 'OK' }));
  second = reduceLive(second, event('output.end'));
  const layout = liveLayout([{ seq: 3, role: 'user', text: 'First' }, { seq: 4, role: 'assistant', text: 'OK' }, { seq: 5, role: 'user', text: 'Second' }, { seq: 6, role: 'assistant', text: 'OK' }], [first, second]);
  assert.deepEqual([...layout.hidden], [4, 6]);
  assert.equal(layout.anchors.get(5)?.[0]?.id, 2);
});

test('reattached text is replaced by the complete saved answer after completion', () => {
  let turn = newLiveTurn(event('output.delta', { text: 'answer suffix' }), 2);
  turn = reduceLive(turn, event('output.delta', { text: 'answer suffix' }));
  turn = reduceLive(turn, event('output.end'));
  turn = reduceLive(turn, event('turn.ended'));
  assert.equal(turn.items[0]?.type === 'text' && turn.items[0].process, true);
  const layout = liveLayout([{ seq: 3, role: 'user', text: 'Check' }, { seq: 4, role: 'assistant', text: 'Complete answer suffix' }], [turn]);
  assert.equal(layout.hidden.size, 0);
});

test('background continuation with identical text consumes separate history records', () => {
  let first = reduceLive(start(), event('output.delta', { text: 'OK' }));
  first = reduceLive(first, event('output.end'));
  let background = newLiveTurn(event('turn.started', { turn_id: 2, origin: 'tool_call', source_turn_id: 1 }), 2);
  background = reduceLive(background, event('output.delta', { text: 'OK' }));
  background = reduceLive(background, event('output.end'));
  const history = [
    { seq: 3, role: 'user', text: 'Check' },
    { seq: 4, role: 'assistant', text: 'OK' },
    { seq: 5, role: 'tool_continuation', text: '[detached:results]\n\n[detached:completed]\ntool: lua_exec\ncall_id: one\nresult:\n{"ok":true}' },
    { seq: 6, role: 'assistant', text: 'OK' },
    { seq: 7, role: 'user', text: 'Next check' },
    { seq: 8, role: 'assistant', text: 'OK' },
  ];
  const layout = liveLayout(history, [first, background]);
  assert.deepEqual(layout.hidden, new Set([4, 5, 6]));
  assert.deepEqual(layout.anchors.get(3), [first, background]);
  assert.deepEqual([...liveLayout(history, []).hidden], [5]);
});

test('only tool_continuation messages are hidden in saved history', () => {
  const failure = '[detached:results]\n\n[detached:failed]\ntool: lua_run\ncall_id: two\nerror:\nfailed';
  const history = [
    { seq: 1, role: 'user', text: '[detached:results] What does this mean?' },
    { seq: 2, role: 'tool_continuation', text: failure },
    { seq: 3, role: 'assistant', text: failure },
    { seq: 4, role: 'user', text: 'Explain this:\n' + failure },
    { seq: 5, role: 'user', text: '[detached:results]\n\n[detached:completed]\nExample' },
  ];
  assert.deepEqual([...liveLayout(history, []).hidden], [2]);
});
