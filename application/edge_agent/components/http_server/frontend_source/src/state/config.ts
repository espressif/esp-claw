import { createSignal, createStore, reconcile } from 'solid-js';
import {
  fetchConfigGroups,
  fetchConfigOperation,
  ApiError,
  COMPONENT_FIELDS,
  GROUP_FIELDS,
  type ConfigComponent,
  type ConfigComponentStatus,
  type ConfigMeta,
  type ConfigOperation,
  fetchStatus,
  saveConfigPatch,
  type AppConfig,
  type ConfigGroup,
  type StatusInfo,
} from '../api/client';

import { t } from '../i18n';
import { pushToast } from './toast';

/* ── Runtime status ─────────────────────────────────────────────────── */

const [status, setStatus] = createSignal<StatusInfo | null>(null);
export const appStatus = status;

const [connected, setConnected] = createSignal(false);
let currentGeneration = 0;
const [generation, setGeneration] = createSignal(0);
const [configError, setConfigError] = createSignal(false);
export const deviceConnected = connected;
export function configGeneration() {
  void generation();
  return currentGeneration;
}
export const configSyncError = configError;
const [providers, setProviders] = createSignal<Record<string, ConfigComponentStatus>>({});
export const appConfigProviders = providers;
export const componentAvailable = (id: string) => providers()[id]?.available ?? false;
const [applying, setApplying] = createSignal(false);
export const configApplying = applying;
const [wifiApplyingCount, setWifiApplyingCount] = createSignal(0);
export const wifiConnecting = () => wifiApplyingCount() > 0;

function updateProviders(meta: ConfigMeta) {
  if (!meta || !Array.isArray(meta.providers)) throw new Error(t('configSyncFailed'));
  setProviders((previous) => ({ ...previous, ...Object.fromEntries(meta.providers.map((item) => [item.id, item])) }));
}

let statusRequest: Promise<StatusInfo> | undefined;
let statusSeq = 0;
const DISCONNECT_FAILURE_THRESHOLD = 3;
let consecutiveStatusFailures = 0;

export function reloadStatus(options?: { fresh?: boolean }): Promise<StatusInfo> {
  // A forced disk refresh must not share an in-flight cached poll.
  if (statusRequest && !options?.fresh) return statusRequest;
  const seq = ++statusSeq;
  const request = fetchStatus(AbortSignal.timeout(options?.fresh ? 8000 : 4000), options)
    .then((next) => {
      if (seq < statusSeq) return next;
      consecutiveStatusFailures = 0;
      const restarted = status() !== null && status()!.boot_id !== next.boot_id;
      setStatus(next);
      setConnected(true);
      if (restarted) invalidateConfig();
      if (restarted) pushToast(t('deviceRestarted'), 'info', 8000);
      return next;
    })
    .catch((err) => {
      if (seq < statusSeq) throw err;
      consecutiveStatusFailures += 1;
      if (status() === null || consecutiveStatusFailures >= DISCONNECT_FAILURE_THRESHOLD) {
        setConnected(false);
      }
      throw err;
    })
    .finally(() => {
      if (statusRequest === request) statusRequest = undefined;
    });
  statusRequest = request;
  return request;
}

// Remount page state and reject responses belonging to an earlier device lifetime.
export function invalidateConfig() {
  pending.clear();
  setConfigStore(reconcile({}));
  setLoadedGroups(new Set<ConfigGroup>());
  setConfigError(false);
  setProviders({});
  setWifiApplyingCount(0);
  currentGeneration += 1;
  setGeneration(currentGeneration);
}

/* ── Partial configuration cache ────────────────────────────────────── */

const [configStore, setConfigStore] = createStore<Partial<AppConfig>>({});
const [loadedGroups, setLoadedGroups] = createSignal(new Set<ConfigGroup>());
const pending = new Map<ConfigGroup, Promise<void>>();

export const appConfig = () => configStore;

export function isGroupLoaded(group: ConfigGroup) {
  return loadedGroups().has(group);
}

/** Load the requested groups if they are not already cached. Concurrent
 * callers share a single in-flight fetch per group. */
export async function ensureConfigGroups(groups: ConfigGroup[]): Promise<void> {
  const missing = Array.from(new Set(groups.filter((group) => !loadedGroups().has(group))));
  if (missing.length === 0) return;

  const toFetch = missing.filter((group) => !pending.has(group));

  if (toFetch.length > 0) {
    const task = reloadConfigGroups(toFetch).finally(() => {
      for (const group of toFetch) {
        if (pending.get(group) === task) pending.delete(group);
      }
    });
    for (const group of toFetch) pending.set(group, task);
  }

  await Promise.all(missing.map((group) => pending.get(group)).filter(Boolean) as Promise<void>[]);
}

const CONFIG_APPLY_TIMEOUT_MS = 75000;
const CONFIG_POLL_MS = 500;
const LOST_RESPONSE_RECOVERY_MS = 15000;

async function waitForOperation(id: number, version: number) {
  const deadline = Date.now() + CONFIG_APPLY_TIMEOUT_MS;
  while (Date.now() < deadline) {
    if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
    await new Promise((resolve) => window.setTimeout(resolve, CONFIG_POLL_MS));
    let result: ConfigOperation;
    try {
      result = await fetchConfigOperation(id);
    } catch (error) {
      // A channel change can interrupt a poll while the device continues applying.
      if (error instanceof ApiError) throw error;
      continue;
    }
    if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
    updateProviders(result._meta);
    if (result.done) return result;
  }
  throw new Error(t('configApplyTimeout'));
}

function buildSaveResult(result: ConfigOperation, components: ConfigComponent[]) {
  return {
    ...result,
    inactive: components.some((id) => providers()[id]?.state === 'saved'),
    requires_restart: components.some((id) => providers()[id]?.state === 'requires_restart'),
    unavailable: components.some((id) => providers()[id]?.state === 'unavailable'),
  };
}

/** Force-reload a set of groups, bypassing the cache. */
export async function reloadConfigGroups(groups: ConfigGroup[], signal?: AbortSignal): Promise<void> {
  if (groups.length === 0) return;
  const version = configGeneration();
  let data = await fetchConfigGroups(groups, signal);
  // A portal can be recreated on another interface, with no access to the previous page's storage.
  while (version === configGeneration() && data._meta.pending_operation_id) {
    const wifiPending = data._meta.providers.some((item) => item.id === 'wifi' && item.state === 'applying');
    if (wifiPending) setWifiApplyingCount((count) => count + 1);
    try {
      try {
        await waitForOperation(data._meta.pending_operation_id, version);
      } catch (error) {
        // A newer submission replaces the previous operation. Read authoritative values below.
        if (!(error instanceof ApiError && error.status === 404)) throw error;
      }
      data = await fetchConfigGroups(groups);
      if (wifiPending) void reloadStatus().catch(() => undefined);
    } finally {
      if (wifiPending && version === configGeneration()) setWifiApplyingCount((count) => Math.max(0, count - 1));
    }
  }
  if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
  const { _meta, ...values } = data;
  updateProviders(_meta);
  setConfigStore((draft) => { Object.assign(draft, values as Partial<AppConfig>); });
  setConfigError(false);
  setLoadedGroups((prev) => {
    const next = new Set(prev);
    groups.forEach((group) => next.add(group));
    return next;
  });
}

export async function saveConfig(patch: Partial<AppConfig>) {
  const version = configGeneration();
  await reloadStatus();
  if (version !== configGeneration() || configError()) throw new Error(t('configSyncFailed'));
  const components = (Object.keys(COMPONENT_FIELDS) as ConfigComponent[]).filter(
    (id) => COMPONENT_FIELDS[id].some((field) => Object.hasOwn(patch, field)),
  );
  const groups = Array.from(new Set(components.map((id) =>
    Object.keys(GROUP_FIELDS).find((group) =>
      GROUP_FIELDS[group as ConfigGroup].some((field) =>
        (COMPONENT_FIELDS[id] as readonly string[]).includes(field)),
    ) as ConfigGroup,
  )));
  await ensureConfigGroups(groups);
  const revisions: Record<string, number> = {};
  const preFailed = new Map<ConfigComponent, string>();
  for (const id of components) {
    const status = providers()[id];
    if (!status) throw new Error(t('configSyncFailed'));
    revisions[id] = status.revision;
    if (status.state === 'failed') preFailed.set(id, status.error);
  }
  const touchesWifi = components.includes('wifi');
  const touchesStation = Object.hasOwn(patch, 'wifi_ssid') || Object.hasOwn(patch, 'wifi_password');
  setApplying(true);
  if (touchesStation) setWifiApplyingCount((count) => count + 1);
  try {
    let accepted: ConfigOperation;
    try {
      accepted = await saveConfigPatch(patch, revisions);
    } catch (error) {
      if (!touchesWifi || error instanceof ApiError || version !== configGeneration()) throw error;
      // The POST response can be lost during a Wi-Fi channel change. Never replay the write;
      // poll authoritative component state until the device becomes reachable again.
      const deadline = Date.now() + LOST_RESPONSE_RECOVERY_MS;
      let refreshed = false;
      while (version === configGeneration()) {
        const remaining = deadline - Date.now();
        if (remaining <= 0) break;
        try {
          await reloadConfigGroups(groups, AbortSignal.timeout(Math.min(4000, remaining)));
          refreshed = true;
          break;
        } catch (readError) {
          const name = (readError as Error).name;
          if (readError instanceof ApiError ||
              !(readError instanceof TypeError || name === 'TimeoutError' || name === 'AbortError')) {
            break;
          }
        }
        const wait = Math.min(CONFIG_POLL_MS, deadline - Date.now());
        if (wait <= 0) break;
        await new Promise((resolve) => window.setTimeout(resolve, wait));
      }
      if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
      if (refreshed) {
        void reloadStatus().catch(() => undefined);
        const allRecovered = components.every((id) => {
          const item = providers()[id];
          if (!item || item.state === 'failed' || item.state === 'applying') return false;
          return item.revision === revisions[id]! + 1 || (item.revision === revisions[id] && preFailed.has(id));
        });
        if (allRecovered) {
          return buildSaveResult({
            operation_id: 0,
            done: true,
            ok: true,
            error: '',
            _meta: { providers: components.map((id) => providers()[id]!) },
          }, components);
        }
        const newFailureId = components.find((id) => {
          const item = providers()[id];
          return item?.state === 'failed' && (!preFailed.has(id) || item.error !== preFailed.get(id));
        });
        const failureId = newFailureId ?? components.find((id) => {
          const item = providers()[id];
          return item?.state === 'failed' && Boolean(item.error);
        });
        if (failureId) {
          throw new Error(providers()[failureId]?.error || t('saveError'));
        }
      }
      throw new Error(t('configApplyTimeout'));
    }
    if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
    updateProviders(accepted._meta);
    const result = accepted.done ? accepted : await waitForOperation(accepted.operation_id, version);
    if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
    await reloadConfigGroups(groups);
    if (touchesWifi) void reloadStatus().catch(() => undefined);
    if (!result.ok) {
      throw new Error(result.error || t('saveError'));
    }
    return buildSaveResult(result, components);
  } finally {
    if (touchesStation && version === configGeneration()) setWifiApplyingCount((count) => Math.max(0, count - 1));
    setApplying(false);
  }
}
