import { downloadApp } from './repo-provider.ts'
import { parseBundle, MAX_BUNDLE } from './bundle.ts'
import { parseAppManifest } from './app-parser.ts'
import type { AppFile, LoadedApp, SimulatorMocks, SimulatorParams } from './types.ts'

const MAX_MANIFEST_BYTES = 4096
const MAX_LAUNCH_PATH_BYTES = 255
const SIMULATOR_MOCK_FILE = 'simulator/mock.json'
// Map hardware-facing Lua modules to public peripheral names.
const MODULE_PERIPHERALS: Record<string, string> = {
  audio: 'speaker',
  button: 'button',
  camera: 'camera',
  display: 'display',
  gpio: 'gpio',
  ir: 'ir',
  imu: 'imu',
  lcd: 'display',
  led_strip: 'ws2812',
  lvgl: 'display',
  mcpwm: 'motor',
  touch: 'display',
}
const LUA_REQUIRE_PATTERN = /\brequire\s*(?:\(\s*)?["']([^"']+)["']/g

function parseSimulatorMocks(text: string): SimulatorMocks {
  const parsed = JSON.parse(text) as SimulatorMocks
  if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
    if (parsed.args !== undefined && (!parsed.args || typeof parsed.args !== 'object' || Array.isArray(parsed.args))) {
      throw new Error(`${SIMULATOR_MOCK_FILE} args must define an object`)
    }
    return parsed
  }
  throw new Error(`${SIMULATOR_MOCK_FILE} must define an object`)
}

export function inferLuaPeripherals(files: AppFile[]): string[] {
  const peripherals = new Set<string>()
  for (const file of files) {
    if (!file.path.endsWith('.lua') || !file.text) continue
    for (const match of file.text.matchAll(LUA_REQUIRE_PATTERN)) {
      const peripheral = Object.hasOwn(MODULE_PERIPHERALS, match[1]) && MODULE_PERIPHERALS[match[1]]
      if (peripheral) peripherals.add(peripheral)
    }
  }
  return Array.from(peripherals).sort()
}

export function appStorageRoot(id: string): string {
  return `/storage/apps/${id}`
}

export function loadBundle(bytes: Uint8Array, source?: SimulatorParams): LoadedApp {
  const contents = parseBundle(bytes)
  const launcher = contents.get('launcher.json')
  if (!launcher || launcher.length > MAX_MANIFEST_BYTES || contents.has('SKILL.md')) throw new Error('Expected an App with a valid launcher.json')
  const decoder = new TextDecoder('utf-8', { fatal: true })
  const manifest = parseAppManifest(decoder.decode(launcher), source?.runtimeId)
  const virtualRoot = appStorageRoot(manifest.id)
  for (const path of [manifest.entry, manifest.icon]) {
    if (!path) continue
    if (!contents.has(path)) throw new Error(`Missing App file: ${path}`)
    if (new TextEncoder().encode(`${virtualRoot}/${path}`).length > MAX_LAUNCH_PATH_BYTES) throw new Error(`App path too long: ${path}`)
  }
  const files = Array.from(contents, ([path, content]) => ({
    path, content, text: path.endsWith('.lua') ? decoder.decode(content) : undefined,
  }))
  const mock = contents.get(SIMULATOR_MOCK_FILE)
  const simulatorMocks = mock ? parseSimulatorMocks(decoder.decode(mock)) : {}
  return {
    source, manifest, files, entry: manifest.entry, virtualRoot,
    peripherals: inferLuaPeripherals(files),
    capabilityMocks: simulatorMocks.capability ?? {},
    simulatorMocks,
  }
}

export async function loadLocalBundle(file: File): Promise<LoadedApp> {
  if (file.size > MAX_BUNDLE) throw new Error('App bundle too large')
  return loadBundle(new Uint8Array(await file.arrayBuffer()))
}

export async function loadApp(source: SimulatorParams): Promise<LoadedApp> {
  const { bytes, runtimeId } = await downloadApp(source)
  return loadBundle(bytes, { ...source, runtimeId })
}
