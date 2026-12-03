/* Mirrors the Agent memory layout under DATA (claw-core manager/layout.rs and long_term.rs). */
export const PROFILE_DIR = '/agent/profile';
export const LONG_TERM_GLOBAL_JOURNAL = '/agent/long_term/g/memory_records.jsonl';
export const LONG_TERM_AGENT_DIR = '/agent/long_term/a';
export const LONG_TERM_JOURNAL_FILE = 'memory_records.jsonl';
/** Profile documents above this size make the Agent fail to build its context (claw-memory). */
export const PROFILE_MAX_BYTES = 8192;

export type MemoryItem = { content: string; tags: string[]; seq: number };
export type MemoryGroup = { scope: string; items: MemoryItem[] };

/** Replay a long-term memory journal: the last `put` per id wins, `del` removes it, torn lines are skipped. */
export function replayJournal(text: string): MemoryItem[] {
  const live = new Map<string, MemoryItem>();
  for (const line of text.split('\n')) {
    if (!line.trim()) continue;
    let record: { t?: string; id?: unknown; content?: unknown; tags?: unknown; seq?: unknown };
    try {
      record = JSON.parse(line);
    } catch {
      continue;
    }
    if (typeof record.id !== 'string') continue;
    if (record.t === 'del') {
      live.delete(record.id);
    } else if (record.t === 'put' && typeof record.content === 'string') {
      const tags = Array.isArray(record.tags)
        ? record.tags.filter((tag) => typeof tag === 'string')
        : [];
      live.set(record.id, { content: record.content, tags, seq: Number(record.seq) || 0 });
    }
  }
  return [...live.values()].sort((a, b) => a.seq - b.seq);
}

/** Render memory groups as read-only text; empty groups are omitted. */
export function formatMemoryGroups(groups: MemoryGroup[]): string {
  return groups
    .filter((group) => group.items.length > 0)
    .map((group) => {
      const lines = group.items.map((item) =>
        item.tags.length ? `- ${item.content} [${item.tags.join(', ')}]` : `- ${item.content}`,
      );
      return [`# ${group.scope}`, ...lines].join('\n');
    })
    .join('\n\n');
}
