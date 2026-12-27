import type { SimulatorParams } from './types.ts'

export const labOrigin = new URL(import.meta.env?.VITE_SKILLS_LAB_WEB_BASE || 'https://skills-lab.esp-claw.com').origin

export function readSimulatorParams(search = window.location.search): SimulatorParams | null {
  const query = new URLSearchParams(search)
  if (!query.has('source')) {
    if (query.has('app') || query.has('repo')) throw new Error('This link has expired. Reopen the App from Skills Lab.')
    if (!['metadata', 'bundle', 'project', 'version_id', 'manifest'].some(key => query.has(key))) return null
  }
  if (query.get('source') !== 'skills-lab-v3') throw new Error('Unsupported App source. Reopen the App from Skills Lab.')
  function required(key: string) {
    const value = query.get(key)
    if (!value || query.getAll(key).length !== 1) throw new Error(`Invalid or missing parameter: ${key}`)
    return value
  }
  const project = required('project')
  const version = required('version')
  const versionId = required('version_id')
  const metadata = required('metadata')
  const expected = `${labOrigin}/api/v1/projects/${encodeURIComponent(project)}/versions/${encodeURIComponent(version)}`
  if (metadata !== expected || new URL(metadata).href !== expected || version === 'latest') {
    throw new Error('Expected a fixed version from the configured Skills Lab site.')
  }
  // bundle and manifest are download hints. Resolve fresh URLs from the trusted version response.
  return { project, version, versionId, runtimeId: query.get('runtime_id') || undefined, metadata }
}

export function buildWebUrl(source: SimulatorParams): string {
  return `${labOrigin}/en/projects/${encodeURIComponent(source.project)}?version=${encodeURIComponent(source.version)}`
}
