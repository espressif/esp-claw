const TAR_BLOCK = 512;
const TAR_MAX_DEPTH = 3;
const TAR_MAX_FILES = 50;

type BlobBytes = Uint8Array<ArrayBuffer>;

import type { AppConfig, ConfigGroup } from './configSchema';
export type { AppConfig, ConfigGroup, ConfigComponent } from './configSchema';
export { GROUP_FIELDS, COMPONENT_FIELDS, SECRET_CONFIG_FIELDS } from './configSchema';

export type ConfigComponentStatus = {
  id: import('./configSchema').ConfigComponent;
  group: ConfigGroup;
  available: boolean;
  apply_mode: 'runtime' | 'restart';
  revision: number;
  active_revision: number;
  state: 'applied' | 'applying' | 'saved' | 'requires_restart' | 'failed' | 'unavailable';
  error: string;
};
export type ConfigMeta = { providers: ConfigComponentStatus[]; pending_operation_id?: number };
export type ConfigResponse = Partial<AppConfig> & { _meta: ConfigMeta };
export type ConfigOperation = {
  operation_id: number;
  done: boolean;
  ok: boolean;
  error: string;
  _meta: ConfigMeta;
};

/** Build a partial-write patch containing only keys whose values differ
 * from the baseline. Unchanged secrets are omitted so masked GET values
 * are never written back to NVS. */
export function diffConfigPatch(
  current: Partial<AppConfig>,
  baseline: Partial<AppConfig>,
): Partial<AppConfig> {
  const patch: Partial<AppConfig> = {};
  for (const key of Object.keys(current) as (keyof AppConfig)[]) {
    const next = current[key] ?? '';
    const prev = baseline[key] ?? '';
    if (next !== prev) {
      patch[key] = next;
    }
  }
  return patch;
}

export function blankConfig(): Partial<AppConfig> {
  return {};
}

/** Cumulative run time counters reported by the device, all in one unit. */
export type CpuCounters = { total: number; idle: number[] };

export type StatusInfo = {
  board?: string;
  firmware_version?: string;
  memory?: {
    internal_total?: number;
    internal_free: number;
    internal_min_free: number;
    internal_largest_block: number;
    psram_total?: number;
    psram_free: number;
    http_stack_free: number;
  };
  /** Cumulative run time counters; absent when the firmware lacks FreeRTOS run time stats. */
  cpu?: CpuCounters;
  uptime_s?: number;
  reset_reason?: string;
  tasks?: number;
  runtime_ready: boolean;
  boot_id: string;
  wifi_connected: boolean;
  ip: string;
  sta_ssid?: string;
  sta_error?: string;
  /** dBm, 0 while disconnected. */
  sta_rssi?: number;
  ap_active: boolean;
  ap_ssid: string;
  ap_ip: string;
  wifi_mode: string;
  storage_base_path: string;
  /**
   * DATA filesystem capacity. Optional when the board has no space provider.
   * Firmware caches this (~30s); pass `fresh=1` to force a rescan.
   */
  disk?: {
    total_bytes: number;
    free_bytes: number;
  };
  /** Compiled automation services. */
  automation: { router: boolean; scheduler: boolean };
};

export type FileEntry = {
  name: string;
  path: string;
  is_dir: boolean;
  size: number;
};

export type WechatLoginStatus = {
  ok?: boolean;
  active?: boolean;
  completed?: boolean;
  configured?: boolean;
  session_key?: string;
  status?: string;
  message?: string;
  qr_data_url?: string;
  /** Returned only when `completed=true` – the actual WeChat token. The
   * frontend must display this for user review and save it explicitly. */
  token?: string;
  account_id?: string;
  user_id?: string;
  base_url?: string;
};

function parseErrorText(text: string, fallback: string): string {
  if (text) {
    try {
      const parsed = JSON.parse(text);
      if (parsed && typeof parsed === 'object' && typeof parsed.error === 'string') {
        return parsed.error;
      }
    } catch {
      /* not JSON, return plain text */
    }
    return text;
  }
  return fallback;
}

async function parseError(response: Response, fallback: string): Promise<Error> {
  let text = '';
  try {
    text = await response.text();
  } catch {
    /* ignore */
  }
  return new Error(parseErrorText(text, fallback));
}

export class ApiError extends Error {
  constructor(public status: number, message: string) { super(message); }
}

export async function request<T>(
  url: string,
  init: RequestInit | undefined,
  fallbackError: string,
): Promise<T> {
  const response = await fetch(url, {
    cache: 'no-store',
    ...init,
  });
  if (!response.ok) {
    const error = await parseError(response, fallbackError);
    throw new ApiError(response.status, error.message);
  }
  const contentType = response.headers.get('Content-Type') || '';
  if (contentType.includes('application/json')) {
    return (await response.json()) as T;
  }
  return (await response.text()) as unknown as T;
}

export function fetchStatus(signal?: AbortSignal, options?: { fresh?: boolean }) {
  const path = options?.fresh ? '/api/status?fresh=1' : '/api/status';
  return request<StatusInfo>(path, { signal }, 'Failed to load status');
}

/** Fetch a subset of the configuration, filtered by group names. */
export function fetchConfigGroups(groups: ConfigGroup[] | 'all', signal?: AbortSignal) {
  const reqSignal = signal ?? AbortSignal.timeout(10000);
  if (groups === 'all') {
    return request<ConfigResponse>('/api/config', { signal: reqSignal }, 'Failed to load config');
  }
  if (groups.length === 0) {
    return Promise.resolve({ _meta: { providers: [] } } as ConfigResponse);
  }
  const qs = 'groups=' + encodeURIComponent(groups.join(','));
  return request<ConfigResponse>('/api/config?' + qs, { signal: reqSignal }, 'Failed to load config');
}

/** Fetch individual named fields (advanced). */
export function fetchConfigFields(fields: (keyof AppConfig)[]) {
  if (fields.length === 0) return Promise.resolve({ _meta: { providers: [] } } as ConfigResponse);
  const qs = 'fields=' + encodeURIComponent(fields.join(','));
  return request<ConfigResponse>('/api/config?' + qs, { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
}

/** Partial save: only keys present in the patch are written; absent
 * keys remain untouched in NVS. */
export function saveConfigPatch(patch: Partial<AppConfig>, revisions: Record<string, number>) {
  return request<ConfigOperation>('/api/config', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ ...patch, _revisions: revisions }),
    signal: AbortSignal.timeout(10000),
  }, 'Failed to submit configuration');
}
export function fetchConfigOperation(operation: number) {
  return request<ConfigOperation>('/api/config/operations?operation_id=' + operation,
    { signal: AbortSignal.timeout(4000) }, 'Failed to read configuration operation');
}


export async function fetchFileList(path: string, signal?: AbortSignal) {
  const entries = new Map<string, FileEntry>();
  let offset = 0;
  for (;;) {
    const page = await request<{ path: string; entries: FileEntry[]; next_offset?: number | null }>(
      '/api/files?path=' + encodeURIComponent(path) + '&offset=' + offset + '&limit=32',
      { signal }, 'Failed to load file list');
    for (const entry of page.entries) entries.set(entry.path, entry);
    if (page.next_offset == null) return { path: page.path, entries: [...entries.values()] };
    if (page.next_offset <= offset) throw new Error('Invalid directory page');
    offset = page.next_offset;
  }
}

export function fileUrl(path: string) {
  return '/files' + path.split('/').map(encodeURIComponent).join('/');
}

export async function fetchFileContent(path: string, options: { allowMissing?: boolean; signal?: AbortSignal } = {}) {
  const response = await fetch(fileUrl(path), { cache: 'no-store', signal: options.signal });
  if (!response.ok) {
    if (options.allowMissing && response.status === 404) {
      return { content: '', missing: true };
    }
    throw await parseError(response, 'Failed to load file');
  }
  return { content: await response.text(), missing: false };
}

export type UploadProgressHandler = (loaded: number, total: number) => void;

const UPLOAD_CHUNK_BYTES = 32 * 1024;
const UPLOAD_CHUNK_RETRIES = 2;
const UPLOAD_CHUNK_RETRY_DELAY_MS = 300;

async function sendUploadRequest(
  url: string,
  body: Blob,
  fallbackError: string,
  onProgress?: UploadProgressHandler,
): Promise<unknown> {
  if (!onProgress) {
    return request<unknown>(url, { method: 'POST', body }, fallbackError);
  }
  return new Promise<unknown>((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open('POST', url);
    xhr.upload.onprogress = (event) => {
      const total = event.lengthComputable && event.total > 0 ? event.total : body.size;
      onProgress(Math.min(event.loaded, total), total);
    };
    xhr.onload = () => {
      if (xhr.status >= 200 && xhr.status < 300) {
        onProgress(body.size, body.size);
        const contentType = xhr.getResponseHeader('Content-Type') || '';
        const text = xhr.responseText || '';
        if (contentType.includes('application/json') && text) {
          try {
            resolve(JSON.parse(text));
            return;
          } catch {
            /* fall through */
          }
        }
        resolve(text);
        return;
      }
      reject(new ApiError(xhr.status, parseErrorText(xhr.responseText || '', fallbackError)));
    };
    xhr.onerror = () => reject(new Error(fallbackError));
    xhr.onabort = () => reject(new Error(fallbackError));
    onProgress(0, body.size);
    xhr.send(body);
  });
}

async function uploadBlob(
  path: string,
  body: Blob,
  fallbackError: string,
  onProgress?: UploadProgressHandler,
): Promise<unknown> {
  if (body.size <= UPLOAD_CHUNK_BYTES) {
    return sendUploadRequest(
      '/api/files/upload?path=' + encodeURIComponent(path),
      body,
      fallbackError,
      onProgress,
    );
  }

  onProgress?.(0, body.size);
  let offset = 0;
  let lastResult: unknown = { ok: true };
  while (offset < body.size) {
    const end = Math.min(offset + UPLOAD_CHUNK_BYTES, body.size);
    const chunk = body.slice(offset, end);
    const query = offset === 0 ? `&offset=0&total=${body.size}` : `&offset=${offset}`;
    const url = '/api/files/upload?path=' + encodeURIComponent(path) + query;
    const chunkProgress = onProgress
      ? (loaded: number) => onProgress(Math.min(offset + loaded, body.size), body.size)
      : undefined;

    let chunkError: unknown;
    let uploaded = false;
    for (let attempt = 0; attempt <= UPLOAD_CHUNK_RETRIES; attempt++) {
      try {
        lastResult = await sendUploadRequest(url, chunk, fallbackError, chunkProgress);
        uploaded = true;
        break;
      } catch (err) {
        chunkError = err;
        const retryable = !(err instanceof ApiError) || err.status === 408;
        if (!retryable || attempt === UPLOAD_CHUNK_RETRIES) break;
        await new Promise((resolve) => setTimeout(resolve, UPLOAD_CHUNK_RETRY_DELAY_MS));
      }
    }
    if (!uploaded) {
      if (offset > 0) {
        // Remove partial file when an intermediate chunk fails permanently.
        await deletePath(path).catch(() => undefined);
      }
      throw chunkError;
    }
    offset = end;
    onProgress?.(offset, body.size);
  }
  return lastResult;
}

export async function saveFileContent(path: string, content: string | Blob) {
  const body =
    content instanceof Blob ? content : new Blob([content], { type: 'text/plain; charset=utf-8' });
  return uploadBlob(path, body, 'Failed to save file');
}

export async function uploadFile(path: string, file: File, onProgress?: UploadProgressHandler) {
  return uploadBlob(path, file, 'Failed to upload file', onProgress);
}

export async function createFolder(path: string, options: { recursive?: boolean } = {}) {
  const body: { path: string; recursive?: boolean } = { path };
  if (options.recursive) {
    body.recursive = true;
  }
  return request<unknown>(
    '/api/files/mkdir',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    },
    'Failed to create folder',
  );
}

export async function deletePath(path: string, options: { recursive?: boolean } = {}) {
  let url = '/api/files?path=' + encodeURIComponent(path);
  if (options.recursive) {
    url += '&recursive=1';
  }
  return request<unknown>(url, { method: 'DELETE' }, 'Failed to delete path');
}

function makeBlobBytes(size: number): BlobBytes {
  return new Uint8Array(new ArrayBuffer(size));
}

function tarHeader(name: string, size: number): BlobBytes {
  const buf = makeBlobBytes(TAR_BLOCK);
  const enc = new TextEncoder();
  const write = (offset: number, len: number, val: string) => {
    const bytes = enc.encode(val);
    buf.set(bytes.subarray(0, Math.min(bytes.length, len)), offset);
  };
  write(0, 100, name);
  write(100, 8, '0000644\0');
  write(108, 8, '0000000\0');
  write(116, 8, '0000000\0');
  write(124, 12, size.toString(8).padStart(11, '0') + '\0');
  write(136, 12, '00000000000\0');
  buf[156] = 48; // '0' = regular file
  // checksum placeholder (spaces)
  for (let i = 148; i < 156; i++) buf[i] = 32;
  let chksum = 0;
  for (const byte of buf) chksum += byte;
  write(148, 7, chksum.toString(8).padStart(6, '0') + '\0');
  buf[155] = 32;
  return buf;
}

type CollectedFile = { path: string; relativeName: string; size: number };

async function collectFiles(
  basePath: string,
  prefix: string,
  depth: number,
  result: CollectedFile[],
  signal?: AbortSignal,
): Promise<void> {
  if (depth > TAR_MAX_DEPTH || result.length >= TAR_MAX_FILES) return;
  signal?.throwIfAborted();
  const data = await fetchFileList(basePath, signal);
  for (const entry of data.entries ?? []) {
    signal?.throwIfAborted();
    if (result.length >= TAR_MAX_FILES) break;
    const name = prefix ? prefix + '/' + entry.name : entry.name;
    if (entry.is_dir) {
      await collectFiles(entry.path, name, depth + 1, result, signal);
    } else {
      result.push({ path: entry.path, relativeName: name, size: entry.size });
    }
  }
}

export async function downloadFolderTar(
  path: string,
  onProgress?: (done: number, total: number) => void,
  signal?: AbortSignal,
): Promise<Blob> {
  const files: CollectedFile[] = [];
  await collectFiles(path, '', 1, files, signal);
  if (files.length === 0) {
    throw new Error('No files found in directory');
  }

  const total = files.length;
  const parts: BlobPart[] = [];

  for (const [i, f] of files.entries()) {
    signal?.throwIfAborted();
    const resp = await fetch(fileUrl(f.path), { cache: 'no-store', signal });
    if (!resp.ok) throw new Error(`Failed to download ${f.path}`);
    const content: BlobBytes = new Uint8Array(await resp.arrayBuffer());

    parts.push(tarHeader(f.relativeName, content.length));
    parts.push(content);
    const pad = (TAR_BLOCK - (content.length % TAR_BLOCK)) % TAR_BLOCK;
    if (pad > 0) parts.push(makeBlobBytes(pad));

    onProgress?.(i + 1, total);
  }

  parts.push(makeBlobBytes(TAR_BLOCK * 2));
  return new Blob(parts, { type: 'application/x-tar' });
}

export async function startWechatLogin(accountId: string, force = true) {
  return request<WechatLoginStatus>(
    '/api/wechat/login/start',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ account_id: accountId, force }),
    },
    'Failed to start WeChat login',
  );
}

export async function pollWechatLoginStatus() {
  return request<WechatLoginStatus>(
    '/api/wechat/login/status',
    undefined,
    'Failed to read WeChat login status',
  );
}

export async function cancelWechatLogin() {
  return request<WechatLoginStatus>(
    '/api/wechat/login/cancel',
    { method: 'POST' },
    'Failed to cancel WeChat login',
  );
}

export type SkillsLabAccountInfo = {
  available: boolean;
  signed_in: boolean;
  pending: boolean;
  account: string;
};

export function fetchSkillsLabAccount() {
  return request<SkillsLabAccountInfo>(
    '/api/skills_lab/account',
    undefined,
    'Failed to read Skills Lab account',
  );
}

export function logoutSkillsLab() {
  return request<{ ok?: boolean; job?: number }>(
    '/api/skills_lab/logout',
    { method: 'POST' },
    'Failed to sign out of Skills Lab',
  );
}

export async function restartDevice() {
  return request<{ ok?: boolean; message?: string }>(
    '/api/restart',
    { method: 'POST' },
    'Failed to restart device',
  );
}

export type WebImLink = { url: string; label: string };
export type WebImMessage = {
  seq: number;
  role: string;
  text: string;
  ts_ms?: number;
  links?: WebImLink[];
};
export type WebImNotice = { id: number; text: string; after: number };

export type WebImStatusResponse = {
  ok?: boolean;
  bound?: boolean;
};

export async function fetchWebimStatus() {
  return request<WebImStatusResponse>(
    '/api/webim/status',
    undefined,
    'Failed to read Web IM status',
  );
}

/** Browser WebSocket URL for live assistant events (`CONFIG_HTTPD_WS_SUPPORT` must be enabled). */
export function webimWebSocketUrl(): string {
  if (typeof window === 'undefined') {
    return 'ws://127.0.0.1/ws/webim';
  }
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  return `${proto}//${window.location.host}/ws/webim`;
}

export type WebImSession = {
  session: string;
  title: string;
  source: string;
  chat_id: string;
  alias: string;
  activity_order: number;
  reply_channel: string;
  can_send: boolean;
  run_state: 'idle' | 'queued' | 'running';
};
export type WebImSessionPage = { items: WebImSession[]; has_more: boolean; next_cursor: number; boot_id: string };
// Keep the same sender for the page even when browser storage is blocked.
let pageClientId = '';
function webClientId(): string {
  if (pageClientId) return pageClientId;
  const key = 'webim.client';
  try {
    pageClientId = sessionStorage.getItem(key) || '';
  } catch { /* Storage can be disabled. */ }
  if (!pageClientId) {
    pageClientId = Array.from(crypto.getRandomValues(new Uint8Array(16)), byte => byte.toString(16).padStart(2, '0')).join('');
    try { sessionStorage.setItem(key, pageClientId); } catch { /* Page identity still works. */ }
  }
  return pageClientId;
}

export type WebImApproval = { code: number; request_id: number; api: string; arguments: string };
export type WebImHistory = { approval?: WebImApproval; delivery_state?: string; messages: WebImMessage[]; notices?: WebImNotice[]; total: number; revision: number; has_more: boolean; next_before: number; run_state: WebImSession['run_state']; boot_id: string };

export function fetchWebimSessions(source = 'all', cursor = 0) {
  return request<WebImSessionPage>(`/api/webim/sessions?source=${encodeURIComponent(source)}&cursor=${cursor}`, { signal: AbortSignal.timeout(10000) }, 'Could not load conversations');
}
export function fetchWebimSession(id: string) {
  return request<WebImSession>(`/api/webim/sessions/${encodeURIComponent(id)}`, { signal: AbortSignal.timeout(10000) }, 'Conversation unavailable');
}
export function fetchWebimHistory(id: string, before = 0) {
  return request<WebImHistory>(`/api/webim/sessions/${encodeURIComponent(id)}/messages?before=${before}`, { signal: AbortSignal.timeout(10000) }, 'Could not load history');
}
export function createWebimSession() {
  return request<WebImSession>('/api/webim/sessions', { method: 'POST' }, 'Could not create conversation');
}
export function renameWebimSession(id: string, title: string) {
  return request<WebImSession>(`/api/webim/sessions/${encodeURIComponent(id)}`, { method: 'PATCH', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ title }) }, 'Could not rename conversation');
}
export function deleteWebimSession(id: string) {
  return request<{ ok: boolean }>(`/api/webim/sessions/${encodeURIComponent(id)}`, { method: 'DELETE' }, 'Could not delete conversation');
}
export function sendWebimMessage(session: string, messageId: string, text: string, files: string[] = [], reply?: { boot_id: string; request_id: number }) {
  return request<{ session_id: number; boot_id: string }>('/api/webim/send', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ session, client_id: webClientId(), client_message_id: messageId, text, files, ...reply }),
    signal: AbortSignal.timeout(15000),
  }, 'Could not send message');
}

export function cancelWebimTurn(session: string) {
  return request<{ ok: boolean }>(`/api/webim/sessions/${encodeURIComponent(session)}/cancel`, { method: 'POST', signal: AbortSignal.timeout(10000) }, 'Could not stop generation');
}

export type LlmModelQuery = {
  base_url: string;
  backend_type: string;
  auth_type: string;
  api_key: string;
};

export function fetchLlmModels(query: LlmModelQuery, signal: AbortSignal) {
  return request<{ models: string[]; truncated: boolean }>(
    '/api/llm/models',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(query),
      signal: AbortSignal.any([signal, AbortSignal.timeout(25000)]),
    },
    'Could not fetch models',
  );
}
