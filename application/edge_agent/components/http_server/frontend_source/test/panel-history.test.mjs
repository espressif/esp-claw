import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import ts from 'typescript';

const source = await readFile(new URL('../src/state/panelHistory.ts', import.meta.url), 'utf8');
const code = ts.transpileModule(source, {
  compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.ESNext },
}).outputText;
const { createPanelHistory } = await import(
  'data:text/javascript;base64,' + Buffer.from(code).toString('base64')
);

function history() {
  const entries = [{ page: 'chat' }];
  const listeners = new Set();
  let index = 0,
    pending = 0;
  return {
    entries,
    listeners,
    state: () => entries[index],
    push: (state) => {
      entries.splice(++index);
      entries.push(state);
    },
    replace: (state) => {
      entries[index] = state;
    },
    back: () => {
      ++pending;
    },
    subscribe: (listener) => {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    flush() {
      assert.equal(pending, 1);
      pending = 0;
      --index;
      listeners.forEach((listener) => listener());
    },
    nativeBack() {
      --index;
      listeners.forEach((listener) => listener());
    },
  };
}

test('Back dismisses the panel while keeping the current page', () => {
  const host = history(),
    changes = [];
  const panel = createPanelHistory(host, (open) => changes.push(open));
  panel.show();
  panel.show();
  assert.equal(host.entries.length, 2);
  host.nativeBack();
  assert.deepEqual(changes, [true, false]);
  assert.deepEqual(host.state(), { page: 'chat' });
  panel.dispose();
});

test('Navigation runs after the panel history entry is consumed', () => {
  const host = history(),
    changes = [];
  const panel = createPanelHistory(host, (open) => changes.push(open));
  panel.show();
  panel.close(() => host.push({ page: 'settings' }));
  assert.deepEqual(changes, [true]);
  panel.close(() => assert.fail('A repeated tap must not queue another navigation'));
  host.flush();
  assert.deepEqual(host.state(), { page: 'settings' });
  host.nativeBack();
  assert.deepEqual(host.state(), { page: 'chat' });
  panel.dispose();
});

test('Closing an inactive panel navigates without changing history', () => {
  const host = history();
  let called = 0;
  const panel = createPanelHistory(host, () => assert.fail('No state change expected'));
  panel.close(() => ++called);
  assert.equal(called, 1);
  assert.equal(host.entries.length, 1);
  panel.dispose();
});

test('Nested panels close in order and preserve other history state', () => {
  const host = history(),
    outer = [],
    inner = [];
  host.replace({ page: 'chat', retained: 42 });
  const first = createPanelHistory(host, (value) => outer.push(value));
  const second = createPanelHistory(host, (value) => inner.push(value));
  first.show();
  second.show();
  host.nativeBack();
  assert.deepEqual(inner, [true, false]);
  assert.deepEqual(outer, [true]);
  host.nativeBack();
  assert.deepEqual(outer, [true, false]);
  assert.equal(host.state().retained, 42);
  first.dispose();
  second.dispose();
});

test('Unmount removes listeners and its marker without undoing route navigation', () => {
  const host = history();
  let continuation = 0;
  const panel = createPanelHistory(host, () => {});
  panel.show();
  panel.close(() => ++continuation);
  panel.dispose();
  assert.equal(host.listeners.size, 0);
  assert.deepEqual(host.state(), { page: 'chat' });
  host.flush();
  assert.equal(continuation, 0);
});
