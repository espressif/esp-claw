export type DocRefType = "branch" | "tag";

export interface VersionEntry {
  ref: string;
  type: DocRefType;
  url: string;
}

export interface MergedVersionEntry extends VersionEntry {
  isCurrent: boolean;
}

export interface GroupedVersions {
  master: MergedVersionEntry | null;
  tags: MergedVersionEntry[];
  branches: MergedVersionEntry[];
}

export const CURRENT_DOC_REF: string =
  typeof __DOC_REF__ !== "undefined" ? __DOC_REF__ : "master";

export const CURRENT_DOC_REF_TYPE: DocRefType =
  typeof __DOC_REF_TYPE__ !== "undefined" && __DOC_REF_TYPE__ === "tag"
    ? "tag"
    : "branch";

export const VERSIONS_MANIFEST_URL: string =
  typeof __DOC_VERSIONS_URL__ !== "undefined"
    ? __DOC_VERSIONS_URL__
    : "https://dl.espressif.com/AE/esp-claw/website/version.json";

const SEMVER_RE =
  /^v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$/;
const NAT_CHUNK_RE = /(\d+|\D+)/g;
const FETCH_TIMEOUT_MS = 8000;

const versionListCache = new Map<string, Promise<VersionEntry[]>>();

function isValidHttpUrl(value: string): boolean {
  try {
    const parsed = new URL(value);
    return parsed.protocol === "http:" || parsed.protocol === "https:";
  } catch {
    return false;
  }
}

function normalizeVersionEntry(raw: unknown): VersionEntry | null {
  if (!raw || typeof raw !== "object") return null;
  const record = raw as Record<string, unknown>;
  const ref = typeof record.ref === "string" ? record.ref.trim() : "";
  const type = record.type === "tag" || record.type === "branch" ? record.type : null;
  const url = typeof record.url === "string" ? record.url.trim() : "";
  if (!ref || !type || !url || !isValidHttpUrl(url)) return null;
  return { ref, type, url };
}

function parseVersionManifest(payload: unknown): VersionEntry[] {
  const list = Array.isArray(payload)
    ? payload
    : payload && typeof payload === "object" && Array.isArray((payload as Record<string, unknown>).versions)
      ? ((payload as Record<string, unknown>).versions as unknown[])
      : [];

  const entries: VersionEntry[] = [];
  for (const item of list) {
    const normalized = normalizeVersionEntry(item);
    if (normalized) entries.push(normalized);
  }
  return entries;
}

export function fetchVersionList(url: string = VERSIONS_MANIFEST_URL): Promise<VersionEntry[]> {
  if (!url) return Promise.resolve([]);

  const cached = versionListCache.get(url);
  if (cached) return cached;

  const request = (async () => {
    const controller = typeof AbortController !== "undefined" ? new AbortController() : null;
    const timer =
      controller && typeof globalThis.setTimeout === "function"
        ? globalThis.setTimeout(() => controller.abort(), FETCH_TIMEOUT_MS)
        : null;

    try {
      const resp = await fetch(url, {
        signal: controller?.signal,
        headers: { Accept: "application/json" },
      });
      if (!resp.ok) return [];
      const data: unknown = await resp.json();
      return parseVersionManifest(data);
    } catch {
      return [];
    } finally {
      if (timer !== null && typeof globalThis.clearTimeout === "function") {
        globalThis.clearTimeout(timer);
      }
    }
  })();

  versionListCache.set(url, request);
  return request;
}

function compareNaturalDesc(a: string, b: string): number {
  const chunksA = a.toLowerCase().match(NAT_CHUNK_RE) ?? [];
  const chunksB = b.toLowerCase().match(NAT_CHUNK_RE) ?? [];
  const len = Math.max(chunksA.length, chunksB.length);

  for (let i = 0; i < len; i++) {
    const ca = chunksA[i];
    const cb = chunksB[i];
    if (ca === undefined) return 1;
    if (cb === undefined) return -1;

    const numA = /^\d+$/.test(ca);
    const numB = /^\d+$/.test(cb);
    if (numA && numB) {
      const diff = Number(cb) - Number(ca);
      if (diff !== 0) return diff;
    } else if (numA !== numB) {
      return numA ? -1 : 1;
    } else if (ca !== cb) {
      return ca < cb ? 1 : -1;
    }
  }
  return 0;
}

function comparePrereleaseDesc(a: string, b: string): number {
  const tokensA = a.split(".");
  const tokensB = b.split(".");
  const len = Math.max(tokensA.length, tokensB.length);

  for (let i = 0; i < len; i++) {
    const ta = tokensA[i];
    const tb = tokensB[i];
    if (ta === undefined) return 1;
    if (tb === undefined) return -1;

    const numA = /^\d+$/.test(ta);
    const numB = /^\d+$/.test(tb);
    if (numA && numB) {
      const diff = Number(tb) - Number(ta);
      if (diff !== 0) return diff;
    } else if (numA !== numB) {
      return numA ? 1 : -1;
    } else {
      const la = ta.toLowerCase();
      const lb = tb.toLowerCase();
      if (la !== lb) return la < lb ? 1 : -1;
    }
  }
  return 0;
}

function compareTagsDesc(a: VersionEntry, b: VersionEntry): number {
  const ma = SEMVER_RE.exec(a.ref);
  const mb = SEMVER_RE.exec(b.ref);

  if (ma && mb) {
    for (let i = 1; i <= 3; i++) {
      const diff = Number(mb[i]) - Number(ma[i]);
      if (diff !== 0) return diff;
    }
    const preA = ma[4];
    const preB = mb[4];
    if (preA === undefined && preB === undefined) return 0;
    if (preA === undefined) return -1;
    if (preB === undefined) return 1;
    return comparePrereleaseDesc(preA, preB);
  }
  if (ma) return -1;
  if (mb) return 1;
  return compareNaturalDesc(a.ref, b.ref);
}

export function mergeAndGroupVersions(
  remoteEntries: VersionEntry[],
  currentRef: string,
  currentType: DocRefType,
  currentOrigin: string,
): GroupedVersions {
  const byRef = new Map<string, MergedVersionEntry>();

  for (const entry of remoteEntries) {
    if (!entry.ref || byRef.has(entry.ref)) continue;
    byRef.set(entry.ref, {
      ...entry,
      isCurrent: entry.ref === currentRef,
    });
  }

  if (currentRef && !byRef.has(currentRef)) {
    const safeOrigin = currentOrigin.replace(/\/+$/, "");
    byRef.set(currentRef, {
      ref: currentRef,
      type: currentType,
      url: safeOrigin ? `${safeOrigin}/` : "/",
      isCurrent: true,
    });
  }

  let master: MergedVersionEntry | null = null;
  const tags: MergedVersionEntry[] = [];
  const branches: MergedVersionEntry[] = [];

  for (const entry of byRef.values()) {
    if (entry.ref === "master") {
      master = entry;
    } else if (entry.type === "tag") {
      tags.push(entry);
    } else {
      branches.push(entry);
    }
  }

  tags.sort(compareTagsDesc);
  branches.sort((a, b) => compareNaturalDesc(a.ref, b.ref));

  return { master, tags, branches };
}

export function buildVersionTargetHref(
  entry: VersionEntry,
  currentLocation: { pathname: string; search?: string; hash?: string },
): string {
  const pathname = currentLocation.pathname || "/";
  const search = currentLocation.search || "";
  const hash = currentLocation.hash || "";
  const suffix = `${pathname}${search}${hash}`;
  return new URL(suffix, entry.url).toString();
}
