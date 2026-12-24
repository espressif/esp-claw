import { createMemo, createSignal, createStore, onCleanup, reconcile, snapshot } from 'solid-js';
import { ApiError, type WebImApproval, cancelWebimTurn, createWebimSession, deleteWebimSession, fetchWebimHistory, fetchWebimSession, fetchWebimSessions, renameWebimSession, sendWebimMessage, webimWebSocketUrl, type WebImMessage, type WebImNotice, type WebImSession } from '../api/client';
import { t } from '../i18n';
import { interruptLive, liveLayout, MAX_LIVE_TURNS, newLiveTurn, reduceLive, type AgentEvent, type LiveTurn } from './webimLive';

type PendingMessage = { id: string; text: string; files: string[]; afterSeq?: number; state: 'sending' | 'accepted' | 'failed' };
type ChatRow = { key: string; message?: WebImMessage; notice?: WebImNotice; pending?: PendingMessage; turn?: LiveTurn };
type Thread = { approval?: WebImApproval; replying?: boolean; total: number; turns: LiveTurn[]; awaitingBase?: number; streamGap: boolean; messages: WebImMessage[]; notices: WebImNotice[]; draft: string; files: string[]; before: number; more: boolean; loading: boolean; scroll: number; loaded: boolean; error: string; pending?: PendingMessage; run: WebImSession['run_state']; stopping: boolean; delivery: string };
const emptyThread = (): Thread => ({ total: 0, turns: [], streamGap: false, messages: [], notices: [], draft: '', files: [], before: 0, more: false, loading: false, scroll: -1, loaded: false, error: '', run: 'idle', stopping: false, delivery: '' });
const pendingText = (pending: PendingMessage) => pending.text + pending.files.map(file => `\n/files${file}`).join('');
const pendingSaved = (messages: WebImMessage[], pending: PendingMessage) =>
  pending.afterSeq !== undefined &&
  messages.some(message => message.role === 'user' && message.seq > pending.afterSeq! && message.text === pendingText(pending));
const resetPendingForBoot = (pending?: PendingMessage): PendingMessage | undefined =>
  pending ? { ...pending, afterSeq: undefined, state: 'failed' } : undefined;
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
    setCatalog((draft) => { reconcile(typeof next === 'function' ? next(draft.sessions) : next, 'session')(draft.sessions); });
  const [active, setActive] = createSignal('');
  const [source, setSource] = createSignal('all');
  const [more, setMore] = createSignal(false);
  const [online, setOnline] = createSignal(true);
  const [error, setError] = createSignal('');
  const [threads, setThreads] = createStore<Record<string, Thread>>({ '': emptyThread() });
  const [noticeRevision, setNoticeRevision] = createSignal(0);
  let cursor = 0, boot = '', disposed = false, refreshing = false, refreshAgain = false, creating = false;
  const inFlightLoads = new Map<string, { generation: number; promise: Promise<void> }>();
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
  const ensureThread = (draft: Record<string, Thread>, id: string) => (draft[id] ??= emptyThread());
  const publishNotices = (id: string, notices: WebImNotice[], force = false) => {
    const current = threads[id]?.notices ?? [];
    if (!force && sameNotices(current, notices)) return;
    setThreads((draft) => { ensureThread(draft, id).notices = notices; });
    if (id === active()) setNoticeRevision(value => value + 1);
  };
  const applyNotice = (id: string, notice: WebImNotice) => {
    if (!id || disposed || !notice.text) return;
    const current = threads[id]?.notices ?? [];
    if (current.some(item => item.id === notice.id)) return;
    publishNotices(id, mergeNotices(current, [notice]));
  };
  const remember = (id: string) => { try { localStorage.setItem(STORAGE_KEY, id); } catch { /* Storage can be disabled. */ } };
  const checkBoot = (next: string): boolean => {
    const restarted = Boolean(boot && boot !== next);
    if (restarted) {
      setThreads((draft) => {
        for (const id of Object.keys(draft)) {
          const entry = draft[id]!;
          const pending = entry.pending;
          Object.assign(entry, {
            approval: undefined,
            replying: false,
            messages: [],
            notices: [],
            total: 0,
            turns: [],
            streamGap: false,
            awaitingBase: undefined,
            loaded: false,
            loading: false,
            run: 'idle',
            stopping: false,
            more: false,
            pending: resetPendingForBoot(pending),
          });
          generations.set(id, (generations.get(id) ?? 0) + 1);
        }
      });
      inFlightLoads.clear();
      setError(t('chatRestarted') as string);
    }
    boot = next;
    return restarted;
  };
  const list = async (append = false, selectedSource = source()) => {
    const generation = ++listGeneration;
    const page = await fetchWebimSessions(selectedSource, append ? cursor : 0);
    if (disposed || generation !== listGeneration) return;
    checkBoot(page.boot_id);
    cursor = page.next_cursor; setMore(page.has_more);
    const old = sessions();
    const retained = !append && !page.has_more ? old.filter(s => selectedSource !== 'all' && s.source !== selectedSource || s.session === active() && !threads[s.session]?.loaded) : old;
    const merged = new Map(retained.map(s => [s.session, s]));
    page.items.forEach(s => merged.set(s.session, s));
    setSessions([...merged.values()].sort((a, b) => b.activity_order - a.activity_order || a.session.localeCompare(b.session)));
    setOnline(true); setError('');
  };
  const load = (id: string, older = false): Promise<void> => {
    if (!id || disposed) return Promise.resolve();
    const activeLoad = inFlightLoads.get(id);
    if (activeLoad) {
      if (!older) pendingLoad.add(id);
      return activeLoad.promise;
    }
    pendingLoad.delete(id);
    let generation = (generations.get(id) ?? 0) + 1;
    generations.set(id, generation);
    const entry = { generation, promise: Promise.resolve() };
    entry.promise = (async () => {
      setThreads((draft) => { ensureThread(draft, id).loading = true; });
      try {
        const page = await fetchWebimHistory(id, older ? (threads[id]?.before ?? 0) : 0);
        if (disposed || generations.get(id) !== generation) return;
        const restarted = checkBoot(page.boot_id);
        if (restarted) {
          generation = (generations.get(id) ?? generation) + 1;
          generations.set(id, generation);
          entry.generation = generation;
          inFlightLoads.set(id, entry);
        }
        const previous = threads[id] ?? emptyThread();
        const current: Thread = restarted
          ? { ...emptyThread(), pending: resetPendingForBoot(previous.pending) }
          : previous;
        const messages = new Map(current.messages.map(m => [m.seq, m]));
        page.messages.forEach(m => messages.set(m.seq, m));
        const incoming = page.notices ?? [];
        const local = current.notices;
        // A history response started before the push must not hide that delivery.
        const notices = older || noticeMax(incoming) < noticeMax(local) ? mergeNotices(local, incoming) : incoming;
        const pending = current.pending;
        const turns = current.turns.map(turn => page.run_state === 'idle' && Date.now() - turn.lastEventAt > 5000 ? interruptLive(turn) : turn);
        const runState = turns.some(turn => turn.state === 'running') ? 'running' : page.run_state;
        setThreads((draft) => {
          Object.assign(ensureThread(draft, id), {
            total: page.total,
            turns,
            approval: page.approval,
            messages: [...messages.values()].filter(m => m.seq <= page.total).sort((a, b) => a.seq - b.seq),
            loaded: true,
            loading: false,
            error: page.approval && page.approval.request_id === current.approval?.request_id ? current.error : '',
            run: runState,
            stopping: runState === 'idle' ? false : current.stopping,
            delivery: page.delivery_state ?? '',
            ...(older || !current.loaded ? { before: page.next_before, more: page.has_more } : {}),
            pending: pending && pending.state !== 'sending' && pendingSaved(page.messages, pending) ? undefined : pending,
          });
        });
        publishNotices(id, notices, restarted);
        setOnline(true);
      } catch (e) {
        if (!disposed && generations.get(id) === generation) {
          const message = (e as Error).message;
          setThreads((draft) => { Object.assign(ensureThread(draft, id), { loading: false, error: message }); });
          if (message.includes('session_not_found')) {
            pendingLoad.delete(id);
            const remaining = sessions().filter(s => s.session !== id);
            setSessions(remaining);
            if (active() === id) {
              const next = remaining[0]?.session ?? '';
              setThreads((draft) => { ensureThread(draft, next); });
              setActive(next); remember(next); void load(next);
            }
          }
        }
      } finally {
        if (inFlightLoads.get(id)?.generation === generation) {
          inFlightLoads.delete(id);
          if (!disposed && generations.get(id) === generation && pendingLoad.has(id)) {
            pendingLoad.delete(id);
            void load(id);
          }
        }
      }
    })();
    inFlightLoads.set(id, entry);
    return entry.promise;
  };
  const loadLatest = async (id: string) => {
    await load(id);
    while (!disposed && inFlightLoads.has(id)) {
      await inFlightLoads.get(id)!.promise;
    }
  };
  const select = async (id: string) => {
    const previous = active();
    setThreads((draft) => {
      if (previous !== id && draft[previous]) {
        draft[previous]!.turns = draft[previous]!.turns.map(interruptLive);
        draft[previous]!.streamGap = true;
      }
      ensureThread(draft, id);
    });
    setActive(id); remember(id);
    void watch(id).catch(e => { if (!disposed) setError(e.message); });
    await load(id);
  };
  const fresh = () => {
    const previous = active();
    setThreads((draft) => {
      if (draft[previous]) {
        draft[previous]!.turns = draft[previous]!.turns.map(interruptLive);
        draft[previous]!.streamGap = true;
      }
    });
    setActive(''); remember(''); void watch('').catch(() => {});
  };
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
    if (reply) setThreads((state) => { Object.assign(ensureThread(state, id), { replying: true, error: '' }); });
    else setThreads((state) => { Object.assign(ensureThread(state, id), { pending, draft: '', files: [], error: '' }); });
    try {
      // Replies resume an existing turn, so they have no optimistic history entry.
      if (!reply) {
        if (!id) {
          const created = await createWebimSession();
          if (disposed) return;
          id = created.session;
          setThreads((state) => {
            state[id] = { ...emptyThread(), ...snapshot(state['']!), pending };
            state[''] = emptyThread();
          });
          setSessions(prev => [created, ...prev]);
          if (active() === '') { setActive(id); remember(id); }
        }
        await watch(id);
        await loadLatest(id);
        if (disposed) return;
        if (!retry || pending.afterSeq === undefined) pending = { ...pending, afterSeq: threads[id]?.total ?? 0 };
        generations.set(id, (generations.get(id) ?? 0) + 1);
        inFlightLoads.delete(id);
        setThreads((state) => { Object.assign(ensureThread(state, id), { awaitingBase: pending.afterSeq, loading: false, error: '', pending }); });
      }
      const receipt = await sendWebimMessage(id, messageId, text, files, reply);
      if (disposed) return;
      checkBoot(receipt.boot_id);
      if (reply) {
        setThreads((state) => {
          const entry = state[id];
          if (!entry) return;
          if (entry.draft.trim() === text) entry.draft = '';
          if (entry.approval?.request_id === reply.request_id) entry.approval = undefined;
        });
        return;
      }
      const current = threads[id] ?? emptyThread();
      const turn = current.turns.findLast(turn => turn.afterSeq === pending.afterSeq);
      setThreads((state) => {
        Object.assign(ensureThread(state, id), {
          run: turn ? turn.state === 'running' ? 'running' : 'idle' : 'queued',
          pending: pendingSaved(current.messages, pending) ? undefined : { ...pending, state: 'accepted' },
        });
      });
      await load(id);
    } catch (e) {
      if (reply) {
        const op = threads[id]?.approval;
        if (!disposed && op?.request_id === reply.request_id) {
          const hint = e instanceof ApiError && e.status === 400 ? t('chatApprovalHint').replace('{code}', String(op.code)) : t('chatApprovalFailed');
          setThreads((state) => { ensureThread(state, id).error = hint; });
        }
      } else if (!disposed) {
        const currentMessages = threads[id]?.messages ?? [];
        setThreads((state) => {
          Object.assign(ensureThread(state, id), {
            error: (e as Error).message,
            pending: pendingSaved(currentMessages, pending) ? undefined : { ...pending, state: 'failed' },
          });
        });
      }
    } finally {
      creating = false;
      if (reply && !disposed && threads[id]) {
        setThreads((state) => { if (state[id]) state[id]!.replying = false; });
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
    inFlightLoads.delete(id);
    pendingLoad.delete(id);
    const remaining = sessions().filter(s => s.session !== id);
    setSessions(remaining);
    if (active() === id) await select(remaining[0]?.session ?? '');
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
    setThreads((state) => {
      Object.assign(ensureThread(state, event.session), {
        turns,
        awaitingBase: undefined,
        streamGap: false,
        run: terminal ? 'idle' : 'running',
        ...(terminal ? { stopping: false } : {}),
      });
    });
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
        setThreads((state) => {
          if (!state[id]) return;
          state[id]!.turns = state[id]!.turns.map(interruptLive);
          state[id]!.streamGap = true;
        });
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
      setThreads((state) => {
        for (const entry of Object.values(state)) {
          entry.turns = entry.turns.map(interruptLive);
          entry.streamGap = true;
        }
      });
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
    toggleTurn: (turnId: number) => {
      const id = active();
      setThreads((state) => {
        const turn = state[id]?.turns.find(item => item.id === turnId);
        if (!turn) return;
        turn.open = !turn.open;
        turn.manual = true;
      });
    },
    inspectTurn: (turnId: number) => {
      const id = active();
      setThreads((state) => {
        const turn = state[id]?.turns.find(item => item.id === turnId);
        if (turn && !turn.manual) turn.manual = true;
      });
    },
    toggleTool: (turnId: number, iteration: number, toolId: string, open: boolean) => {
      const id = active();
      setThreads((state) => {
        const turn = state[id]?.turns.find(item => item.id === turnId);
        if (!turn) return;
        const item = turn.items.find(entry => entry.type === 'tool' && entry.iteration === iteration && entry.id === toolId);
        if (!item || item.type !== 'tool') return;
        item.open = open;
        turn.manual = true;
      });
    },
    stop: async () => {
      const id = active();
      if (!id || thread().stopping) return;
      setThreads((state) => { ensureThread(state, id).stopping = true; });
      try {
        await cancelWebimTurn(id);
        if (!disposed && threads[id]) setThreads((state) => { for (const turn of state[id]!.turns) if (turn.state === 'running') turn.cancelRequested = true; });
        await load(id);
      } catch (e) { if (!disposed) setThreads((state) => { Object.assign(ensureThread(state, id), { stopping: false, error: (e as Error).message }); }); }
    },
    sessions, active, source, more, online, error, thread, session, threads, noticeRevision, start, select, fresh, send, rename, remove, load, refresh,
    loadMore: () => list(true),
    filter: async (value: string) => { setSource(value); await list(false, value); },
    draft: (value: string) => setThreads((state) => { ensureThread(state, active()).draft = value; }),
    files: (id: string, values: string[]) => setThreads((state) => { ensureThread(state, id).files = values; }),
    scroll: (value: number) => setThreads((state) => { ensureThread(state, active()).scroll = value; }),
  };
}
