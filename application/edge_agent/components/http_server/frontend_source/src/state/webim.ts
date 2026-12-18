import { batch, createMemo, createSignal, onCleanup } from 'solid-js';
import { createStore, reconcile } from 'solid-js/store';
import { ApiError, type WebImApproval, cancelWebimTurn, createWebimSession, deleteWebimSession, fetchWebimHistory, fetchWebimSession, fetchWebimSessions, renameWebimSession, sendWebimMessage, webimWebSocketUrl, type WebImMessage, type WebImNotice, type WebImSession } from '../api/client';
import { t } from '../i18n';
import { interruptLive, liveLayout, MAX_LIVE_TURNS, newLiveTurn, reduceLive, type AgentEvent, type LiveTurn } from './webimLive';

type PendingMessage = { id: string; text: string; files: string[]; afterSeq: number; state: 'sending' | 'accepted' | 'failed' };
type ChatRow = { key: string; message?: WebImMessage; notice?: WebImNotice; pending?: PendingMessage; turn?: LiveTurn };
type Thread = { approval?: WebImApproval; replying?: boolean; total: number; turns: LiveTurn[]; awaitingBase?: number; streamGap: boolean; messages: WebImMessage[]; notices: WebImNotice[]; draft: string; files: string[]; before: number; more: boolean; loading: boolean; scroll: number; loaded: boolean; error: string; pending?: PendingMessage; run: WebImSession['run_state']; stopping: boolean; delivery: string };
const emptyThread = (): Thread => ({ total: 0, turns: [], streamGap: false, messages: [], notices: [], draft: '', files: [], before: 0, more: false, loading: false, scroll: -1, loaded: false, error: '', run: 'idle', stopping: false, delivery: '' });
const pendingText = (pending: PendingMessage) => pending.text + pending.files.map(file => `\n/files${file}`).join('');
const pendingSaved = (messages: WebImMessage[], pending: PendingMessage) => messages.some(message => message.role === 'user' && message.seq > pending.afterSeq && message.text === pendingText(pending));
const STORAGE_KEY = 'esp-claw-active-session';
const noticeMax = (items: WebImNotice[]) => items.reduce((max, item) => Math.max(max, item.id), 0);
const mergeNotices = (base: WebImNotice[], extra: WebImNotice[]) => {
  const seen = new Set(base.map(item => item.id));
  return [...base, ...extra.filter(item => !seen.has(item.id))].sort((a, b) => a.id - b.id);
};
const sameNotices = (left: WebImNotice[], right: WebImNotice[]) =>
  left.length === right.length && left.every((item, index) => {
    const other = right[index];
    return !!other && item.id === other.id && item.text === other.text && item.after === other.after;
  });

export function createWebChat() {
  const [catalog, setCatalog] = createStore<{ sessions: WebImSession[] }>({ sessions: [] });
  const sessions = () => catalog.sessions;
  const setSessions = (next: WebImSession[] | ((previous: WebImSession[]) => WebImSession[])) =>
    setCatalog('sessions', reconcile(typeof next === 'function' ? next(sessions()) : next, { key: 'session' }));
  const [active, setActive] = createSignal('');
  const [source, setSource] = createSignal('all');
  const [more, setMore] = createSignal(false);
  const [online, setOnline] = createSignal(true);
  const [error, setError] = createSignal('');
  const [threads, setThreads] = createStore<Record<string, Thread>>({ '': emptyThread() });
  const [noticeRevision, setNoticeRevision] = createSignal(0);
  let cursor = 0, boot = '', disposed = false, refreshing = false, refreshAgain = false, creating = false;
  const pendingLoad = new Set<string>();
  let listGeneration = 0;
  let socket: WebSocket | undefined;
  let desiredSession = '';
  const watchers = new Set<{ id: string; resolve: () => void; reject: (error: Error) => void }>();
  const watch = (id: string) => new Promise<void>((resolve, reject) => {
    desiredSession = id;
    const timer = setTimeout(() => { watchers.delete(waiter); reject(new Error(t('chatStreamUnavailable') as string)); }, 5000);
    const waiter = { id, resolve: () => { clearTimeout(timer); watchers.delete(waiter); resolve(); }, reject: (error: Error) => { clearTimeout(timer); watchers.delete(waiter); reject(error); } };
    watchers.add(waiter);
    if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ type: 'subscribe', scope: 'webim', session: id }));
    else connect();
  });
  const generations = new Map<string, number>();
  const thread = (): Thread => threads[active()] ?? threads['']!;
  const pendingMessage = () => { const pending = thread().pending; return pending && !pendingSaved(thread().messages, pending) ? pending : undefined; };
  const layout = createMemo(() => liveLayout(thread().messages, thread().turns));
  // One keyed timeline keeps a turn's DOM when history moves it from a live
  // trailing preview to its saved user message. Polling never remounts rows.
  const rows = createMemo(() => {
    noticeRevision();
    const result: ChatRow[] = [];
    const id = active(), current = layout(), view = thread();
    const appendTurn = (turn: LiveTurn) => result.push({ key: `${id}:turn:${turn.id}`, turn });
    const placed = new Set<number>();
    const place = (after: number) => {
      for (const notice of view.notices) {
        if (notice.after === after && !placed.has(notice.id)) {
          placed.add(notice.id);
          result.push({ key: `${id}:notice:${notice.id}`, notice });
        }
      }
    };
    // after 0 belongs before the first transcript message, which is absent until that page is loaded.
    if (!view.more) place(0);
    for (const message of view.messages) {
      if (!current.hidden.has(message.seq)) result.push({ key: `${id}:message:${message.seq}`, message });
      current.anchors.get(message.seq)?.forEach(appendTurn);
      place(message.seq);
    }
    const last = view.messages.at(-1)?.seq ?? 0;
    if (!view.messages.length ? !view.more : last === view.total) {
      for (const notice of view.notices) {
        if (!placed.has(notice.id) && notice.after >= last) {
          placed.add(notice.id);
          result.push({ key: `${id}:notice:${notice.id}`, notice });
        }
      }
    }
    const pending = pendingMessage();
    if (pending) result.push({ key: `${id}:pending:${pending.id}`, pending });
    current.trailing.forEach(appendTurn);
    return result;
  });
  const session = () => sessions().find(s => s.session === active());
  const ensure = (id: string) => { if (!threads[id]) setThreads(id, emptyThread()); };
  const publishNotices = (id: string, notices: WebImNotice[]) => {
    const current = threads[id]!.notices;
    if (sameNotices(current, notices)) return;
    batch(() => {
      setThreads(id, 'notices', notices);
      if (id === active()) setNoticeRevision(value => value + 1);
    });
  };
  const applyNotice = (id: string, notice: WebImNotice) => {
    if (!id || disposed || !notice.text) return;
    ensure(id);
    if (threads[id]!.notices.some(item => item.id === notice.id)) return;
    publishNotices(id, mergeNotices(threads[id]!.notices, [notice]));
  };
  const remember = (id: string) => { try { localStorage.setItem(STORAGE_KEY, id); } catch { /* Storage can be disabled. */ } };
  const checkBoot = (next: string) => {
    if (boot && boot !== next) {
      for (const id of Object.keys(threads)) {
        const pending = threads[id]!.pending;
        setThreads(id, { approval: undefined, replying: false, messages: [], notices: [], total: 0, turns: [], streamGap: false, awaitingBase: undefined, loaded: false, loading: false, run: 'idle', stopping: false, more: false, pending: pending ? { ...pending, afterSeq: 0, state: 'failed' } : undefined });
        generations.set(id, (generations.get(id) ?? 0) + 1);
      }
      setError(t('chatRestarted') as string);
    }
    boot = next;
  };
  const list = async (append = false) => {
    const generation = ++listGeneration;
    const page = await fetchWebimSessions(source(), append ? cursor : 0);
    if (disposed || generation !== listGeneration) return;
    checkBoot(page.boot_id);
    cursor = page.next_cursor; setMore(page.has_more);
    const old = sessions();
    const retained = !append && !page.has_more ? old.filter(s => source() !== 'all' && s.source !== source() || s.session === active() && !threads[s.session]?.loaded) : old;
    const merged = new Map(retained.map(s => [s.session, s]));
    page.items.forEach(s => merged.set(s.session, s));
    setSessions([...merged.values()].sort((a, b) => b.activity_order - a.activity_order || a.session.localeCompare(b.session)));
    setOnline(true); setError('');
  };
  const load = async (id: string, older = false) => {
    if (!id || disposed) return;
    ensure(id);
    if (threads[id]!.loading) {
      if (!older) pendingLoad.add(id);
      return;
    }
    pendingLoad.delete(id);
    const generation = (generations.get(id) ?? 0) + 1;
    generations.set(id, generation);
    setThreads(id, { loading: true });
    try {
      const page = await fetchWebimHistory(id, older ? threads[id]!.before : 0);
      if (disposed || generations.get(id) !== generation) return;
      checkBoot(page.boot_id);
      const messages = new Map(threads[id]!.messages.map(m => [m.seq, m]));
      page.messages.forEach(m => messages.set(m.seq, m));
      const incoming = page.notices ?? [];
      const local = threads[id]!.notices;
      // A history response started before the push must not hide that delivery.
      const notices = older || noticeMax(incoming) < noticeMax(local) ? mergeNotices(local, incoming) : incoming;
      const pending = threads[id]!.pending;
      const turns = threads[id]!.turns.map(turn => page.run_state === 'idle' && Date.now() - turn.lastEventAt > 5000 ? interruptLive(turn) : turn);
      const run = turns.some(turn => turn.state === 'running') ? 'running' : page.run_state;
      setThreads(id, {
        total: page.total, turns, approval: page.approval,
        messages: [...messages.values()].filter(m => m.seq <= page.total).sort((a, b) => a.seq - b.seq),
        loaded: true, loading: false, error: page.approval && page.approval.request_id === threads[id]!.approval?.request_id ? threads[id]!.error : '', run, stopping: run === 'idle' ? false : threads[id]!.stopping, delivery: page.delivery_state ?? '',
        ...(older || !threads[id]!.loaded ? { before: page.next_before, more: page.has_more } : {}),
        pending: pending && pending.state !== 'sending' && pendingSaved(page.messages, pending) ? undefined : pending,
      });
      publishNotices(id, notices);
      setOnline(true);
    } catch (e) {
      if (!disposed && generations.get(id) === generation) {
        const message = (e as Error).message;
        setThreads(id, { loading: false, error: message });
        if (message.includes('session_not_found')) {
          pendingLoad.delete(id);
          setSessions(prev => prev.filter(s => s.session !== id));
          if (active() === id) {
            const next = sessions()[0]?.session ?? '';
            ensure(next); setActive(next); remember(next); void load(next);
          }
        }
      }
    } finally {
      if (!disposed && pendingLoad.has(id) && threads[id] && !threads[id]!.loading) {
        pendingLoad.delete(id);
        void load(id);
      }
    }
  };
  const select = async (id: string) => {
    if (active() !== id && threads[active()]) setThreads(active(), { turns: thread().turns.map(interruptLive), streamGap: true });
    ensure(id); setActive(id); remember(id);
    void watch(id).catch(e => { if (!disposed) setError(e.message); });
    await load(id);
  };
  const fresh = () => { if (threads[active()]) setThreads(active(), { turns: thread().turns.map(interruptLive), streamGap: true }); setActive(''); remember(''); void watch('').catch(() => {}); };
  const refresh = async () => {
    if (disposed) return;
    if (refreshing) { refreshAgain = true; return; }
    refreshing = true;
    try { await list(); await load(active()); }
    catch (e) { if (!disposed) { setOnline(false); setError((e as Error).message); } }
    finally { refreshing = false; if (refreshAgain && !disposed) { refreshAgain = false; void refresh(); } }
  };
  const send = async (retry = false) => {
    let id = active();
    if (retry && !thread().pending) return;
    if (creating || thread().pending?.state === 'sending') return;
    const draft = thread();
    const text = retry ? draft.pending?.text ?? '' : draft.draft.trim();
    const files = retry ? draft.pending?.files ?? [] : [...draft.files];
    if (!text && !files.length) return;
    const reply = draft.approval && { boot_id: boot, request_id: draft.approval.request_id };
    if (reply && retry) return;
    const messageId = retry ? draft.pending!.id : globalThis.crypto?.randomUUID?.() ?? `w-${Date.now()}-${Math.random().toString(36).slice(2)}`;
    let pending: PendingMessage = { id: messageId, text, files, afterSeq: retry ? draft.pending!.afterSeq : draft.total, state: 'sending' };
    creating = true;
    if (reply) setThreads(id, { replying: true, error: '' });
    else setThreads(id, { pending, draft: '', files: [], error: '' });
    try {
      // Replies resume an existing turn, so they have no optimistic history entry.
      if (!reply) {
        if (!id) {
          const created = await createWebimSession();
          if (disposed) return;
          id = created.session;
          batch(() => {
            setThreads(id, { ...emptyThread(), ...threads[''], pending });
            setThreads('', emptyThread());
            setSessions(prev => [created, ...prev]);
            if (active() === '') { setActive(id); remember(id); }
          });
        }
        await watch(id);
        await load(id);
        if (disposed) return;
        if (!retry) pending = { ...pending, afterSeq: threads[id]!.total };
        generations.set(id, (generations.get(id) ?? 0) + 1);
        setThreads(id, { awaitingBase: pending.afterSeq, loading: false, error: '', pending });
      }
      const receipt = await sendWebimMessage(id, messageId, text, files, reply);
      if (disposed) return;
      checkBoot(receipt.boot_id);
      if (reply) {
        if (threads[id]?.draft.trim() === text) setThreads(id, 'draft', '');
        if (threads[id]?.approval?.request_id === reply.request_id) setThreads(id, 'approval', undefined);
        return;
      }
      const turn = threads[id]!.turns.findLast(turn => turn.afterSeq === pending.afterSeq);
      setThreads(id, { run: turn ? turn.state === 'running' ? 'running' : 'idle' : 'queued', pending: pendingSaved(threads[id]!.messages, pending) ? undefined : { ...pending, state: 'accepted' } });
      await load(id);
    } catch (e) {
      if (reply) {
        const op = threads[id]?.approval;
        if (!disposed && op?.request_id === reply.request_id) {
          const hint = e instanceof ApiError && e.status === 400 ? t('chatApprovalHint').replace('{code}', String(op.code)) : t('chatApprovalFailed');
          setThreads(id, 'error', hint);
        }
      } else if (!disposed) { ensure(id); setThreads(id, { error: (e as Error).message, pending: pendingSaved(threads[id]!.messages, pending) ? undefined : { ...pending, state: 'failed' } }); }
    } finally {
      creating = false;
      if (reply && !disposed && threads[id]) {
        setThreads(id, 'replying', false);
        await load(id);
      }
    }
  };
  const rename = async (id: string, title: string) => {
    const updated = await renameWebimSession(id, title);
    if (!disposed) setSessions(prev => prev.map(s => s.session === id ? updated : s));
  };
  const remove = async (id: string) => {
    await deleteWebimSession(id);
    if (disposed) return;
    generations.set(id, (generations.get(id) ?? 0) + 1);
    setSessions(prev => prev.filter(s => s.session !== id));
    if (active() === id) await select(sessions()[0]?.session ?? '');
    await list();
  };
  const activity = (event: AgentEvent) => {
    if (event.session !== active() || !threads[event.session] || !Number.isInteger(event.turn_id) || event.turn_id < 1) return;
    const current = threads[event.session]!;
    let turns = [...current.turns];
    let index = turns.findIndex(turn => turn.id === event.turn_id);
    if (current.streamGap && event.kind !== 'turn.started') {
      if (event.kind === 'turn.ended' || event.kind === 'closed') { void refresh(); return; }
      if (index >= 0) turns[index] = newLiveTurn(event, turns[index]!.afterSeq);
    }
    if (index < 0) {
      const last = current.messages.at(-1);
      const lastUser = current.messages.findLast(message => message.role === 'user');
      const source = event.origin === 'tool_call' ? turns.find(turn => turn.id === event.source_turn_id) : undefined;
      const base = source?.afterSeq ?? current.awaitingBase ??
        ((event.kind !== 'turn.started' || event.origin === 'tool_call' || last?.role === 'user') && lastUser ? lastUser.seq - 1 : current.total);
      turns = turns.map(interruptLive);
      turns.push(newLiveTurn(event, base));
      turns = turns.slice(-MAX_LIVE_TURNS);
      index = turns.length - 1;
    }
    // Late events from an ended/disconnected turn must not reopen its preview.
    if (turns[index]!.state !== 'running' && event.kind !== 'turn.ended') return;
    turns[index] = reduceLive(turns[index]!, event);
    const terminal = event.kind === 'turn.ended' || event.kind === 'closed';
    setThreads(event.session, { turns, awaitingBase: undefined, streamGap: false, run: terminal ? 'idle' : 'running', ...(terminal ? { stopping: false } : {}) });
    if (event.kind === 'turn.started' || terminal || event.kind === 'input.requested') void refresh();
  };
  const connect = () => {
    if (disposed || (socket && socket.readyState < WebSocket.CLOSING)) return;
    socket = new WebSocket(webimWebSocketUrl());
    socket.onopen = () => {
      socket?.send(JSON.stringify({ type: 'subscribe', scope: 'webim', session: desiredSession || active() }));
      void refresh();
    };
    socket.onmessage = message => {
      let event;
      try { event = JSON.parse(String(message.data)); } catch { return; }
      if (event.type === 'subscribed') {
        checkBoot(event.boot_id);
        for (const waiter of [...watchers]) if (waiter.id === event.session) waiter.resolve();
      } else if (event.type === 'agent.event') activity(event as AgentEvent);
      else if (event.type === 'stream.reset') {
        const id = event.session;
        if (threads[id]) setThreads(id, { turns: threads[id]!.turns.map(interruptLive), streamGap: true });
        void refresh();
      } else if (event.type === 'webim.notice') {
        const id = typeof event.session === 'string' ? event.session : '';
        const noticeId = Number(event.id);
        const after = Number(event.after);
        const text = typeof event.text === 'string' ? event.text : '';
        if (id && text && Number.isInteger(noticeId) && noticeId > 0 && Number.isFinite(after) && after >= 0) {
          applyNotice(id, { id: noticeId, text, after });
        }
      } else if (event.type === 'sessions.changed') void refresh();
    };
    socket.onclose = () => {
      if (disposed) return;
      for (const waiter of [...watchers]) waiter.reject(new Error(t('chatStreamUnavailable') as string));
      for (const id of Object.keys(threads)) setThreads(id, { turns: threads[id]!.turns.map(interruptLive), streamGap: true });
      if (!disposed) setOnline(false);
    };
    socket.onerror = () => socket?.close();
  };
  const start = async () => {
    try {
      await list();
      let saved = '';
      try { saved = localStorage.getItem(STORAGE_KEY) ?? ''; } catch { /* Optional preference. */ }
      if (saved && !sessions().some(s => s.session === saved)) {
        try { const found = await fetchWebimSession(saved); setSessions(prev => [...prev, found]); }
        catch { saved = ''; }
      }
      await select(saved || sessions()[0]?.session || '');
      connect();
    } catch (e) { setError((e as Error).message); setOnline(false); }
  };
  const timer = setInterval(() => { connect(); void refresh(); }, 4000);
  const focus = () => void refresh();
  window.addEventListener('focus', focus);
  onCleanup(() => { disposed = true; clearInterval(timer); window.removeEventListener('focus', focus); socket?.close(); for (const waiter of [...watchers]) waiter.reject(new Error('disposed')); });
  return { layout, rows, pendingMessage, pendingText,
    toggleTurn: (turnId: number) => { const index = thread().turns.findIndex(turn => turn.id === turnId); if (index >= 0) setThreads(active(), 'turns', index, { open: !thread().turns[index]!.open, manual: true }); },
    inspectTurn: (turnId: number) => { const index = thread().turns.findIndex(turn => turn.id === turnId); if (index >= 0 && !thread().turns[index]!.manual) setThreads(active(), 'turns', index, 'manual', true); },
    toggleTool: (turnId: number, iteration: number, toolId: string, open: boolean) => {
      const index = thread().turns.findIndex(turn => turn.id === turnId);
      if (index < 0) return;
      const item = thread().turns[index]!.items.findIndex(item => item.type === 'tool' && item.iteration === iteration && item.id === toolId);
      if (item < 0) return;
      batch(() => {
        setThreads(active(), 'turns', index, 'items', item, { open });
        setThreads(active(), 'turns', index, 'manual', true);
      });
    },
    stop: async () => {
      const id = active();
      if (!id || thread().stopping) return;
      setThreads(id, 'stopping', true);
      try {
        await cancelWebimTurn(id);
        if (!disposed && threads[id]) setThreads(id, 'turns', turn => turn.state === 'running', { cancelRequested: true });
        await load(id);
      } catch (e) { if (!disposed) setThreads(id, { stopping: false, error: (e as Error).message }); }
    },
    sessions, active, source, more, online, error, thread, session, threads, noticeRevision, start, select, fresh, send, rename, remove, load, refresh,
    loadMore: () => list(true),
    filter: async (value: string) => { setSource(value); await list(); },
    draft: (value: string) => setThreads(active(), 'draft', value),
    files: (id: string, values: string[]) => { ensure(id); setThreads(id, 'files', values); },
    scroll: (value: number) => setThreads(active(), 'scroll', value),
  };
}
