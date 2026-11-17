import { Index, Show, createUniqueId, type Component } from 'solid-js';
import { Check, ChevronRight, CircleAlert, LoaderCircle, Wrench } from 'lucide-solid';
import { t } from '../../i18n';
import type { Activity, LiveTurn } from '../../state/webimLive';
import { MarkdownMessage } from './MarkdownMessage';

const seconds = (ms: number) => `${(Math.max(0, ms) / 1000).toFixed(1)}s`;
const toolLabel = (name: string) => {
  switch (name) {
    case 'lua_exec': return t('chatToolExec');
    case 'lua_call': return t('chatToolCall');
    case 'lua_jobs': return t('chatToolJobs');
    case 'lua_read': return t('chatToolRead');
    default: return name;
  }
};

export const ExecutionTurn: Component<{ turn: LiveTurn; markdown: boolean; toggle: () => void; interact: () => void; toggleTool: (iteration: number, toolId: string, open: boolean) => void }> = props => {
  const region = createUniqueId();
  const tools = () => props.turn.items.filter(item => item.type === 'tool');
  const final = () => props.turn.items.filter((item): item is Extract<Activity, { type: 'text' }> => item.type === 'text' && !item.process).at(-1);
  const label = () => props.turn.waiting ? t('chatAwaitingInput') : props.turn.state === 'running' ? t('chatRunning') :
    props.turn.state === 'done' ? t('chatProcessDone') : props.turn.state === 'failed' ? t('chatProcessFailed') :
    props.turn.state === 'cancelled' ? t('chatProcessCancelled') : t('chatProcessInterrupted');
  return <div class="min-w-0 w-full" data-turn={props.turn.id}>
    <div class="mb-4 rounded-xl border border-[var(--color-border-subtle)] text-xs text-[var(--color-text-muted)]">
      <button type="button" class="flex w-full items-center gap-2 rounded-xl px-3 py-3 text-left hover:bg-white/4 focus-visible:outline-2 focus-visible:outline-offset-2" aria-expanded={props.turn.open} aria-controls={region} onClick={() => { props.interact(); props.toggle(); }}>
        <ChevronRight size={14} class={`shrink-0 transition-transform ${props.turn.open ? 'rotate-90' : ''}`} />
        <Show when={props.turn.state === 'running'} fallback={<Show when={props.turn.state === 'done'} fallback={<CircleAlert size={14} />}><Check size={14} /></Show>}><LoaderCircle size={14} class="animate-spin" /></Show>
        <span class="font-medium">{label()}</span>
        <Show when={tools().length}><span>· {tools().filter(item => item.state === 'done' || item.state === 'failed').length}/{tools().length} {t('chatToolSteps')}</span></Show>
        <Show when={props.turn.endedAt !== undefined}><span class="ml-auto tabular-nums">{seconds(props.turn.endedAt! - props.turn.startedAt)}</span></Show>
      </button>
      <Show when={props.turn.open}>
        <div id={region} class="max-h-96 space-y-3 overflow-y-auto border-t border-[var(--color-border-subtle)] px-4 py-3" role="region" aria-label={t('chatExecutionProcess')} onPointerDown={props.interact} onWheel={props.interact} onTouchStart={props.interact} onKeyDown={props.interact}>
          <Show when={props.turn.partial}><p>{t('chatProcessPartial')}</p></Show>
          <Index each={props.turn.items}>{item => <>
            <Show when={item().type === 'text' && (item() as Extract<Activity, { type: 'text' }>).process}>
              <div class="text-[0.82rem] leading-6"><MarkdownMessage preview={props.markdown} text={(item() as Extract<Activity, { type: 'text' }>).text} /></div>
            </Show>
            <Show when={item().type === 'tool'}>{_visible => {
              const tool = () => item() as Extract<Activity, { type: 'tool' }>;
              return <details class="group rounded-lg bg-white/3 px-3 py-2" open={tool().open} onToggle={event => {
                if (event.currentTarget.open === tool().open) return;
                props.interact();
                props.toggleTool(tool().iteration, tool().id, event.currentTarget.open);
              }}>
                <summary class="flex cursor-pointer list-none items-center gap-2">
                  <Show when={tool().state === 'running'} fallback={<Show when={tool().state === 'done'} fallback={<Wrench size={13} class={tool().state === 'failed' ? 'text-red-400' : ''} />}><Check size={13} /></Show>}><LoaderCircle size={13} class="animate-spin" /></Show>
                  <span class="min-w-0 flex-1 break-words">{toolLabel(tool().name)}</span>
                  <span class={tool().state === 'failed' ? 'text-red-400' : ''}>{tool().state === 'running' ? t('chatToolRunning') : tool().state === 'done' ? t('chatToolDone') : tool().state === 'failed' ? t('chatToolFailed') : tool().state === 'background' ? t('chatToolBackground') : t('chatProcessInterrupted')}</span>
                  <Show when={tool().endedAt !== undefined}><span class="tabular-nums">{seconds(tool().endedAt! - tool().startedAt)}</span></Show>
                  <ChevronRight size={12} class="transition-transform group-open:rotate-90" />
                </summary>
                <p class="mt-2 font-mono">{tool().name}</p>
                <Show when={tool().result}><p class="mt-2 font-medium">{t('chatResultPreview')}</p><pre class="mt-1 max-h-40 overflow-auto whitespace-pre-wrap break-all text-[0.7rem] leading-5">{tool().result}</pre></Show>
                <Show when={tool().arguments}><pre class="mt-2 max-h-40 overflow-auto whitespace-pre-wrap break-all text-[0.7rem] leading-5">{tool().arguments}</pre><p class="mt-1 opacity-65">{t('chatArgumentsPreview')}</p></Show>
              </details>;
            }}</Show>
          </>}</Index>
          <Show when={props.turn.waiting}><p>{t('chatAwaitingInput')}</p></Show>
          <Show when={!props.turn.items.length && !props.turn.waiting}><p>{t('chatRunning')}</p></Show>
          <Show when={props.turn.truncated}><p>{t('chatProcessTruncated')}</p></Show>
          <Show when={props.turn.error}><p role="alert" class="text-red-300">{props.turn.error}</p></Show>
        </div>
      </Show>
    </div>
    <Show when={final()?.text}><article class="webim-live-answer text-[0.9rem] leading-7" data-role="assistant" aria-busy={props.turn.state === 'running'}><MarkdownMessage preview={props.markdown} text={final()!.text} /></article></Show>
  </div>;
};
