import type { AppManifest } from './types.ts'
import { validatePath } from './bundle.ts'

const MAX_DISPLAY_NAME_BYTES = 39
const MAX_ARGS_BYTES = 383

export function parseAppManifest(text: string, runtimeId?: string): AppManifest {
  const manifest = JSON.parse(text) as AppManifest
  if (!manifest || typeof manifest !== 'object' || Array.isArray(manifest)) {
    throw new Error('launcher.json must define an object')
  }
  if (manifest.schema_version !== 1) {
    throw new Error('launcher.json schema_version must be 1')
  }
  if (typeof manifest.id !== 'string' || !/^[A-Za-z0-9_-]{1,63}$/.test(manifest.id) || (runtimeId !== undefined && manifest.id !== runtimeId)) {
    throw new Error('Invalid or mismatched App runtime ID')
  }
  if (manifest.display_name !== undefined && (typeof manifest.display_name !== 'string' || !manifest.display_name)) {
    throw new Error('display_name must be a non-empty string')
  }
  manifest.entry = validatePath(manifest.entry)
  if (!manifest.entry.endsWith('.lua')) {
    throw new Error('App entry must be a .lua file')
  }
  if (manifest.icon !== undefined) {
    manifest.icon = validatePath(manifest.icon)
    if (!manifest.icon.endsWith('.jpg') && !manifest.icon.endsWith('.jpeg')) {
      throw new Error('App icon must be a .jpg or .jpeg file')
    }
  }
  if (manifest.args !== undefined && (!manifest.args || typeof manifest.args !== 'object' || Array.isArray(manifest.args))) {
    throw new Error('args must be an object')
  }
  if (manifest.order !== undefined && !Number.isInteger(manifest.order)) throw new Error('order must be an integer')
  if (manifest.visible !== undefined && typeof manifest.visible !== 'boolean') throw new Error('visible must be a boolean')
  const encoder = new TextEncoder()
  if (manifest.visible !== false && (encoder.encode(manifest.display_name ?? manifest.id).length > MAX_DISPLAY_NAME_BYTES ||
      encoder.encode(JSON.stringify(manifest.args ?? {})).length > MAX_ARGS_BYTES)) throw new Error('App exceeds Launcher metadata limits')
  return manifest
}
