import assert from 'node:assert/strict'
import test from 'node:test'
import { buildAppBootstrap } from '../src/app-bootstrap.ts'

const escaped = (text) => Array.from(new TextEncoder().encode(text), (byte) => `\\${String(byte).padStart(3, '0')}`).join('')

test('bootstrap decodes parameters as firmware JSON and searches only the entry directory', () => {
  const app = { virtualRoot: '/apps/demo', entry: 'scripts/main.lua', manifest: { args: { text: '";error("injected")--\n中文', count: 1 } }, simulatorMocks: { args: { count: 2, nested: [true, null, { key: 'value' }] } } }
  const source = buildAppBootstrap(app)
  assert.ok(!source.includes('error("injected")'))
  assert.ok(source.startsWith('args=require("json").decode("'))
  assert.ok(source.includes(escaped('"count":2')))
  assert.ok(source.includes(escaped('"nested":[true,null,{"key":"value"}]')))
  assert.ok(source.includes(`package.path="${escaped('/apps/demo/scripts/?.lua;/apps/demo/scripts/?/init.lua')}"\n`))
  assert.throws(() => buildAppBootstrap({ ...app, simulatorMocks: { args: { bad: Infinity } } }), /JSON values/)
})
