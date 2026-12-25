import assert from 'node:assert/strict'
import test from 'node:test'
import { crc32 } from 'node:zlib'
import { createHash } from 'node:crypto'
import { loadApp, loadLocalBundle, loadBundle } from '../src/app-loader.ts'
import { parseBundle } from '../src/bundle.ts'
import { buildWebUrl, readSimulatorParams } from '../src/params.ts'

const manifest = { schema_version: 1, id: 'demo', entry: 'scripts/main.lua', icon: 'assets/icon.jpg' }
const files = {
  'assets/icon.jpg': Buffer.from([255, 216, 0, 255, 217]),
  'launcher.json': JSON.stringify(manifest),
  'scripts/main.lua': 'require("display")',
  'simulator/mock.json': '{"args":{"test":true}}',
}

function bundle(input = files, mutate = () => {}) {
  let offset = 0
  const chunks = []
  const entries = Object.entries(input).map(([path, data]) => {
    const bytes = Buffer.from(data)
    const entry = { path, offset, size: bytes.length, crc32: crc32(bytes).toString(16).padStart(8, '0') }
    chunks.push(bytes)
    offset += bytes.length
    return entry
  })
  mutate(entries)
  const header = Buffer.from(JSON.stringify({ files: entries }))
  const prefix = Buffer.alloc(16)
  prefix.write('ESPCLAW')
  prefix.writeUInt16LE(1, 8)
  prefix.writeUInt32LE(header.length, 12)
  return Buffer.concat([prefix, header, ...chunks])
}

const origin = 'https://skills-lab.esp-claw.com'
const metadata = origin + '/api/v1/projects/project/versions/1.2.3-beta.1'
const query = new URLSearchParams({
  source: 'skills-lab-v3', project: 'project', version: '1.2.3-beta.1', version_id: 'v1',
  runtime_id: 'demo', metadata, bundle: 'https://other.invalid/stale', manifest: 'https://other.invalid/manifest',
})
const source = readSimulatorParams(query.toString())

test('v3 links pin the project version and keep local mode distinct from invalid links', () => {
  assert.equal(buildWebUrl(source), origin + '/en/projects/project?version=1.2.3-beta.1')
  assert.equal(readSimulatorParams(''), null)
  assert.throws(() => readSimulatorParams('?app=apps/demo/launcher.json'), /Reopen/)
  assert.throws(() => readSimulatorParams('?source=skills-lab-v3'), /missing/)
  const modified = new URLSearchParams(query)
  modified.set('metadata', metadata.replace(origin, 'https://other.invalid'))
  assert.throws(() => readSimulatorParams(modified.toString()), /configured/)
})

test('local App accepts unpublished packages, preserves bytes, and resolves mocks and dependencies', async () => {
  const app = await loadLocalBundle(new File([bundle()], 'demo.espbundle'))
  assert.equal(app.virtualRoot, '/storage/apps/demo')
  assert.equal(app.entry, manifest.entry)
  assert.deepEqual(app.peripherals, ['display'])
  assert.deepEqual(app.simulatorMocks.args, { test: true })
  assert.deepEqual(Buffer.from(app.files[0].content), files['assets/icon.jpg'])
  assert.throws(() => loadBundle(bundle(), { runtimeId: 'different' }), /runtime ID/)
  for (const path of ['launcher.json', manifest.entry, manifest.icon]) {
    const incomplete = { ...files }
    delete incomplete[path]
    assert.throws(() => loadBundle(bundle(incomplete)), /launcher.json|Missing App file/)
  }
})

test('bundle parser rejects corrupt headers, offsets, checksums and unsafe file trees', () => {
  const bytes = bundle()
  for (const pos of [0, 8, 10, 15, bytes.length - 1]) {
    const corrupt = Buffer.from(bytes)
    corrupt[pos] ^= 1
    assert.throws(() => parseBundle(corrupt))
  }
  assert.throws(() => parseBundle(bytes.subarray(0, -1)), /range/)
  assert.throws(() => parseBundle(Buffer.concat([bytes, Buffer.alloc(1)])), /trailing/)
  assert.throws(() => parseBundle(bundle(files, entries => entries[1].offset++)), /range/)
  for (const path of ['../a', 'a/./b', 'a//b', 'a\\b', '/a', 'a:', 'a ', 'a.', 'a\0', '中'.repeat(81)]) {
    assert.throws(() => parseBundle(bundle({ [path]: '' })), /path/)
  }
  for (const pair of [['A', 'a'], ['a', 'a/b'], ['A/b', 'a'], ['e\u0301', 'é'], ['z', 'a']]) {
    assert.throws(() => parseBundle(bundle({ [pair[0]]: '', [pair[1]]: '' })), /path/)
  }
})

test('remote loading uses only verified published App metadata and checks the full download', async t => {
  const bytes = bundle()
  const info = {
    kind: 'app', simulator: true, status: 'published', project_id: 'project', version_id: 'v1',
    version: source.version, runtime_id: 'demo', bundle_url: 'https://assets.example/app.espbundle',
    bundle_size: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex'),
  }
  let changes = {}
  const requested = []
  t.mock.method(globalThis, 'fetch', async (url, options) => {
    assert.equal(options.credentials, 'omit')
    requested.push(String(url))
    if (String(url) === metadata) return Response.json({ ...info, ...changes })
    assert.equal(String(url), info.bundle_url)
    return new Response(bytes)
  })
  assert.equal((await loadApp(source)).manifest.id, 'demo')
  assert.deepEqual(requested, [metadata, info.bundle_url])
  for (changes of [{ kind: 'skill' }, { status: 'withdrawn' }, { simulator: false }, { runtime_id: 'other' },
    { project_id: 'other' }, { version_id: 'other' }, { version: '2.0.0' }]) {
    requested.length = 0
    await assert.rejects(loadApp(source))
    assert.deepEqual(requested, [metadata])
  }
  for (changes of [{ sha256: '0'.repeat(64) }, { bundle_size: bytes.length + 1 }, { bundle_size: bytes.length - 1 }]) {
    await assert.rejects(loadApp(source), /SHA-256|Incomplete|exceeds/)
  }
})
