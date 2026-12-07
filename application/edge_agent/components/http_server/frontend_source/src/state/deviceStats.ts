import type { CpuCounters } from '../api/client';

/** Busy percentages over the interval between two counter samples. */
export type CpuUsage = { total: number; cores: number[] };

const KIB = 1024;
const MIB = KIB * KIB;
const SECONDS_PER_MINUTE = 60;
const SECONDS_PER_HOUR = 60 * SECONDS_PER_MINUTE;
const SECONDS_PER_DAY = 24 * SECONDS_PER_HOUR;

const clampPercent = (value: number) => Math.min(100, Math.max(0, value));

// Null when the samples cannot be compared, e.g. after a device restart.
export function cpuUsage(prev: CpuCounters, next: CpuCounters): CpuUsage | null {
  const span = next.total - prev.total;
  if (!(span > 0) || next.idle.length === 0 || next.idle.length !== prev.idle.length) return null;
  const cores = next.idle.map((idle, core) => clampPercent(100 * (1 - (idle - (prev.idle[core] ?? idle)) / span)));
  return { total: cores.reduce((sum, value) => sum + value, 0) / cores.length, cores };
}

export function usedPercent(total: number, free: number): number {
  return total > 0 ? clampPercent((100 * (total - free)) / total) : 0;
}

export function formatBytes(bytes: number): string {
  if (bytes >= MIB) return `${(bytes / MIB).toFixed(1)} MiB`;
  if (bytes >= KIB) return `${(bytes / KIB).toFixed(1)} KiB`;
  return `${bytes} B`;
}

export function formatUptime(seconds: number): string {
  const days = Math.floor(seconds / SECONDS_PER_DAY);
  const pad = (value: number) => String(value).padStart(2, '0');
  const clock = [
    Math.floor((seconds % SECONDS_PER_DAY) / SECONDS_PER_HOUR),
    Math.floor((seconds % SECONDS_PER_HOUR) / SECONDS_PER_MINUTE),
    Math.floor(seconds % SECONDS_PER_MINUTE),
  ].map(pad).join(':');
  return days > 0 ? `${days}d ${clock}` : clock;
}
