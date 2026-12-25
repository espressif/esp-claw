import { MAX_BUNDLE } from './bundle.ts'
import { labOrigin } from './params.ts'
import type { SimulatorParams } from './types.ts'

export async function downloadApp(source: SimulatorParams): Promise<{ bytes: Uint8Array, runtimeId: string }> {
  if (!globalThis.crypto?.subtle) throw new Error('Skills Lab downloads require HTTPS or localhost for SHA-256 verification.')
  const response = await fetch(source.metadata, { credentials: 'omit', cache: 'no-store', redirect: 'error' })
  if (!response.ok) throw new Error(`Skills Lab metadata: HTTP ${response.status}`)
  const info = await response.json()
  if (info?.kind !== 'app' || info.status !== 'published' || info.simulator !== true) {
    throw new Error('This version is not available for simulation.')
  }
  if (info.project_id !== source.project || info.version !== source.version || info.version_id !== source.versionId ||
      typeof info.runtime_id !== 'string' || !info.runtime_id || (source.runtimeId && info.runtime_id !== source.runtimeId)) {
    throw new Error('Skills Lab version mismatch. Reopen the App from Skills Lab.')
  }
  const size = info.bundle_size
  if (!Number.isSafeInteger(size) || size <= 0 || size > MAX_BUNDLE || !/^[0-9a-f]{64}$/.test(info.sha256) ||
      typeof info.bundle_url !== 'string') throw new Error('Invalid bundle metadata')
  const url = new URL(info.bundle_url)
  if (url.protocol !== 'https:' && url.origin !== labOrigin) throw new Error('Invalid bundle URL')
  const bundle = await fetch(url, { credentials: 'omit' })
  if (!bundle.ok || !bundle.body) throw new Error(`App download: HTTP ${bundle.status}`)
  const bytes = new Uint8Array(size)
  let offset = 0
  const reader = bundle.body.getReader()
  while (true) {
    const { done, value } = await reader.read()
    if (done) break
    if (value.length > size - offset) {
      await reader.cancel()
      throw new Error('Bundle exceeds declared size')
    }
    bytes.set(value, offset)
    offset += value.length
  }
  if (offset !== size) throw new Error('Incomplete bundle download')
  const digest = await crypto.subtle.digest('SHA-256', bytes)
  const hex = Array.from(new Uint8Array(digest), b => b.toString(16).padStart(2, '0')).join('')
  if (hex !== info.sha256) throw new Error('Bundle SHA-256 mismatch')
  return { bytes, runtimeId: info.runtime_id }
}
