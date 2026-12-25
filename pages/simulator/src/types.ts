export interface SimulatorParams {
  project: string
  version: string
  versionId: string
  runtimeId?: string
  metadata: string
}

export interface AppManifest {
  schema_version: number
  id: string
  display_name?: string
  entry: string
  icon?: string
  args?: Record<string, unknown>
  order?: number
  visible?: boolean
  catalog?: { description?: string }
}

export interface CapabilityMocks {
  http_request?: Array<{
    method?: string
    url?: string
    url_contains?: string
    status?: number
    status_text?: string
    body?: string
    body_file?: string
  }>
}

export interface SimulatorMocks {
  args?: Record<string, unknown>
  capability?: CapabilityMocks
  network_radio?: {
    stations?: Array<{
      title: string
      url: string
    }>
  }
}

export interface AppFile {
  path: string
  content: Uint8Array
  text?: string
}

export interface LoadedApp {
  source?: SimulatorParams
  manifest: AppManifest
  files: AppFile[]
  entry: string
  virtualRoot: string
  peripherals: string[]
  capabilityMocks: CapabilityMocks
  simulatorMocks: SimulatorMocks
}
