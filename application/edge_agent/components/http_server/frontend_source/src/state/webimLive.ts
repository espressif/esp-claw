// Ephemeral activity only: never persisted in localStorage or device transcripts.
export type AgentEvent = {
  type: 'agent.event'; session: string; turn_id: number; timestamp_ms: number;
  kind: 'turn.started' | 'iteration.started' | 'output.delta' | 'output.end' | 'tool.started' | 'tool.finished' | 'input.requested' | 'turn.ended' | 'turn.cancelled' | 'turn.interrupted' | 'error' | 'closed';
  origin?: 'user' | 'tool_call'; source_turn_id?: number;
  iteration_id?: number; text?: string; tool_call_id?: string; tool_name?: string;
  arguments?: string; result?: string; ok?: boolean; background?: boolean;
};
export type Activity =
  | { type: 'text'; text: string; iteration: number; process: boolean; ended: boolean }
  | { type: 'tool'; id: string; name: string; arguments: string; result?: string; iteration: number; state: 'running' | 'done' | 'failed' | 'background' | 'interrupted'; startedAt: number; endedAt?: number; open: boolean };
export type LiveTurn = {
  id: number; afterSeq: number; startedAt: number; endedAt?: number; lastEventAt: number;
  state: 'running' | 'done' | 'failed' | 'interrupted' | 'cancelled';
  iteration: number; items: Activity[]; open: boolean; manual: boolean;
  partial: boolean; truncated: boolean; waiting: boolean; error: string; cancelRequested: boolean;
};
export type HistoryMessage = { seq: number; role: string; text: string };
export const isUserPrompt = (message: HistoryMessage) => message.role === 'user';

const MAX_ITEMS = 128, MAX_TEXT = 64 * 1024;
export const MAX_LIVE_TURNS = 16;

export function newLiveTurn(event: AgentEvent, afterSeq: number): LiveTurn {
  return { id: event.turn_id, afterSeq, startedAt: event.timestamp_ms, lastEventAt: Date.now(),
    state: 'running', iteration: 0, items: [], open: true, manual: false,
    partial: event.kind !== 'turn.started', truncated: false, waiting: false, error: '', cancelRequested: false };
}

export function interruptLive(turn: LiveTurn): LiveTurn {
  if (turn.state !== 'running') return turn;
  return { ...turn, state: 'interrupted', endedAt: undefined, waiting: false,
    items: turn.items.map(item => item.type === 'text' ? { ...item, process: true } : item.state === 'running' ? { ...item, state: 'interrupted' } : item) };
}

export function reduceLive(turn: LiveTurn, event: AgentEvent): LiveTurn {
  const next: LiveTurn = { ...turn, items: [...turn.items], lastEventAt: Date.now() };
  const processText = () => { next.items = next.items.map(item => item.type === 'text' ? { ...item, process: true } : item); };
  switch (event.kind) {
    case 'iteration.started':
      if (next.items.length) processText();
      next.iteration = event.iteration_id ?? next.iteration + 1;
      next.waiting = false;
      break;
    case 'output.delta': {
      next.waiting = false;
      const last = next.items.at(-1);
      const textBytes = next.items.reduce((sum, item) => sum + (item.type === 'text' ? item.text.length : 0), 0);
      const text = (event.text ?? '').slice(0, Math.max(0, MAX_TEXT - textBytes));
      if (text.length !== (event.text ?? '').length) next.truncated = true;
      if (last?.type === 'text' && !last.ended && last.iteration === next.iteration) {
        next.items[next.items.length - 1] = { ...last, text: last.text + text };
      } else if (text && next.items.length < MAX_ITEMS) {
        processText();
        next.items.push({ type: 'text', text, iteration: next.iteration, process: false, ended: false });
      } else if (text) next.truncated = true;
      break;
    }
    case 'output.end': {
      const last = next.items.at(-1);
      if (last?.type === 'text') next.items[next.items.length - 1] = { ...last, ended: true };
      break;
    }
    case 'tool.started':
    case 'tool.finished': {
      processText();
      const index = next.items.findIndex(item => item.type === 'tool' && item.id === event.tool_call_id && item.iteration === next.iteration);
      const previous = index >= 0 ? next.items[index] : undefined;
      const tool: Activity = { type: 'tool', id: event.tool_call_id ?? '', name: event.tool_name ?? '', arguments: event.arguments ?? '',
        open: previous?.type === 'tool' ? previous.open : false,
        iteration: next.iteration, result: event.result, startedAt: previous?.type === 'tool' ? previous.startedAt : event.timestamp_ms,
        endedAt: event.kind === 'tool.finished' ? event.timestamp_ms : undefined,
        state: event.kind === 'tool.started' ? 'running' : event.background ? 'background' : event.ok ? 'done' : 'failed' };
      if (index >= 0) next.items[index] = tool;
      else if (next.items.length < MAX_ITEMS) next.items.push(tool);
      else next.truncated = true;
      break;
    }
    case 'input.requested': next.waiting = true; break;
    case 'turn.cancelled':
      next.state = 'cancelled'; processText(); break;
    case 'turn.interrupted':
      return interruptLive(next);
    case 'error': next.state = 'failed'; next.error = event.text ?? ''; break;
    case 'closed': return interruptLive(next);
    case 'turn.ended':
      next.state = next.cancelRequested ? 'cancelled' : next.state === 'running' ? 'done' : next.state;
      next.endedAt = event.timestamp_ms;
      next.waiting = false;
      if (!next.manual) next.open = false;
      next.items = next.items.map(item => item.type === 'tool' && item.state === 'running' ? { ...item, state: 'interrupted' } : item);
      if (next.state === 'cancelled' || next.partial || next.truncated) processText();
      break;
  }
  return next;
}

// Associate received output with committed history by ordered exact matches.
// Partial/reconnected previews never hide a complete persisted answer.
export function liveLayout(messages: HistoryMessage[], turns: LiveTurn[]) {
  const hidden = new Set<number>();
  const anchors = new Map<number, LiveTurn[]>();
  const trailing: LiveTurn[] = [];
  // Keep original sequence numbers for notices, even on a history-only reload.
  const prompts: HistoryMessage[] = [];
  for (const message of messages) {
    if (isUserPrompt(message)) prompts.push(message);
    else if (message.role === 'tool_continuation') hidden.add(message.seq);
  }
  for (const turn of turns) {
    const index = prompts.findIndex(message => message.seq > turn.afterSeq);
    const user = prompts[index];
    if (!user) { trailing.push(turn); continue; }
    const nextUser = prompts[index + 1];
    const candidates = messages.filter(message => message.role === 'assistant' && message.seq > user.seq && (!nextUser || message.seq < nextUser.seq));
    let cursor = 0;
    const lastText = turn.items.filter(item => item.type === 'text').at(-1);
    for (const item of turn.items) {
      if ((turn.partial || turn.truncated) && turn.state !== 'running' && item === lastText) continue;
      if (item.type !== 'text' || !item.ended || !item.text) continue;
      const index = candidates.findIndex((message, i) => i >= cursor && !hidden.has(message.seq) && message.text === item.text);
      if (index >= 0) { hidden.add(candidates[index]!.seq); cursor = index + 1; }
    }
    anchors.set(user.seq, [...(anchors.get(user.seq) ?? []), turn]);
  }
  return { hidden, anchors, trailing };
}
