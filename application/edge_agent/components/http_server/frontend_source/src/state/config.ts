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
function updateProviders(meta: ConfigMeta) {
  if (!meta || !Array.isArray(meta.providers)) throw new Error(t('configSyncFailed'));
  setProviders((previous) => ({ ...previous, ...Object.fromEntries(meta.providers.map((item) => [item.id, item])) }));
}
let statusRequest: Promise<StatusInfo> | undefined;
const DISCONNECT_FAILURE_THRESHOLD = 3;
let consecutiveStatusFailures = 0;

export function reloadStatus(options?: { fresh?: boolean }): Promise<StatusInfo> {
  // A forced disk refresh must not share an in-flight cached poll.
  if (statusRequest && !options?.fresh) return statusRequest;
  const request = fetchStatus(AbortSignal.timeout(options?.fresh ? 8000 : 4000), options)
    .then((next) => {
      consecutiveStatusFailures = 0;
      const restarted = status() !== null && status()!.boot_id !== next.boot_id;
      setStatus(next);
      setConnected(true);
      if (restarted) invalidateConfig();
      if (restarted) pushToast(t('deviceRestarted'), 'info', 8000);
      return next;
    })
    .catch((err) => {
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

/** Force-reload a set of groups, bypassing the cache. */
export async function reloadConfigGroups(groups: ConfigGroup[]): Promise<void> {
  if (groups.length === 0) return;
  const version = configGeneration();
  let data: Awaited<ReturnType<typeof fetchConfigGroups>>;
  try {
    data = await fetchConfigGroups(groups);
  } catch (err) {
    throw err;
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


const CONFIG_APPLY_TIMEOUT_MS = 75000;
const CONFIG_POLL_MS = 500;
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
  for (const id of components) {
    const status = providers()[id];
    if (!status) throw new Error(t('configSyncFailed'));
    revisions[id] = status.revision;
  }
  setApplying(true);
  try {
    let result = await saveConfigPatch(patch, revisions);
    updateProviders(result._meta);
    const deadline = Date.now() + CONFIG_APPLY_TIMEOUT_MS;
    while (!result.done) {
      if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
      if (Date.now() >= deadline) throw new Error(t('configApplyTimeout'));
      await new Promise((resolve) => window.setTimeout(resolve, CONFIG_POLL_MS));
      try {
        result = await fetchConfigOperation(result.operation_id);
        updateProviders(result._meta);
      } catch (error) {
        // Wi-Fi changes can move the browser to another interface. The accepted
        // operation keeps running; a lost poll is not an application failure.
        if (error instanceof ApiError) throw error;
      }
    }
    if (version !== configGeneration()) throw new Error(t('deviceRestarted'));
    await reloadConfigGroups(groups);
    if (!result.ok) throw new Error(result.error || t('saveError'));
    return {
      ...result,
      inactive: components.some((id) => providers()[id]?.state === 'saved'),
      requires_restart: components.some((id) => providers()[id]?.state === 'requires_restart'),
      unavailable: components.some((id) => providers()[id]?.state === 'unavailable'),
    };
  } finally {
    setApplying(false);
  }
}
