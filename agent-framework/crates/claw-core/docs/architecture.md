# Architecture

By Finn (Ziheng) Sheng <zsheng2@ncsu.edu> or <robcholz00@gmail.com>

## Hard constraints

- The entire Agent system runs on exactly one OS thread.
- Physical polling is hierarchical: SessionManager rotates live SessionActors,
  and each SessionActor rotates its own active Agents.
- The design provides cooperative async I/O concurrency, not preemption or
  parallel execution of synchronous CPU work.
- No lock, `RefCell` borrow, persistence guard, or slot borrow may be held while
  polling or awaiting Agent, LLM, or tool code.

## Ownership model

~~~text
AgentRuntime
├── SharedApiManager
└── RuntimeWorker<F, H, T>
    ├── SharedPersistence<F> flush boundary
    └── SessionManager<F, H, T>
        ├── process-global durable ID allocators
        ├── AgentManager<F, H, T>
        └── ManagedSessions<F, H, T>
            ├── durable SessionPersistentState
            └── optional live SessionActor<F, H, T>
                ├── AgentSlots<H, T>
                │   └── optional AgentStream<H, T>
                ├── memory/context assembly policy
                └── optional Multiagent domain state

AgentStream<H, T>
└── checked-out Agent<H, T>
    ├── BaseAgent<H, T>
    └── transient detached-tool runtime
~~~

### AgentRuntime

- `AgentRuntime` owns process-level execution: `SharedApiManager`, `link_api`,
  the single worker lifetime, and the physical persistence flush boundary.
- Its private `RuntimeWorker<F, H, T>` fairly rotates runtime command ingress
  and SessionManager work.
- RuntimeWorker directly calls the SessionManager. There is no second Session
  handle, client, collection, or request protocol.

### SessionManager

- `SessionManager<F, H, T>` owns every Session record, AgentManager, durable ID
  allocator, and live SessionActor.
- It implements create, list, open, delete, shutdown, and one fair actor-poll
  round. It does not own the Runtime worker, API configuration, or persistence
  flush.
- A managed Session consists of its persistence policy, one
  `DurableState<SessionPersistentState>`, and an optional live `SessionActor`.
  Persistent Sessions may remain dormant without an actor until open or delete.
- SessionManager owns `AgentManager`; the worker loop never reads Session
  metadata or calls AgentManager.
- `SessionPersistentState` contains only Session-owned metadata: configuration,
  and the root Agent link. AgentState (including unsettled tool-call recovery),
  transcript, profile, and memory remain canonical in their component stores.
- Permanent deletion is two-stage: SessionActor first reaps physical Agent
  ownership and asks AgentManager to remove Agent-owned stores; SessionManager
  then removes the Session record and directory entry. The public deletion
  acknowledgement completes only after both stages succeed; `Closed(Deleted)`
  is never emitted before the Session record has been removed.
- RuntimeWorker owns only the polling/flush boundary. It forwards lifecycle
  commands to SessionManager and does not understand the Session persistence
  schema.

### SessionActor and AgentSlot

- `SessionActor` is the logical owner of every Agent in its Session.
- `SessionActor` stores one authoritative `AgentSlot` for every logically live
  Agent, keyed by the globally unique `AgentId`.
- A resident Agent is physically stored in its slot. At checkout, the Agent is
  moved exactly once into an owned `AgentStream`; it is not moved on every poll.
- While checked out, the slot retains lifecycle and overview metadata but not a
  second reference to the Agent.
- Every terminal path returns the Agent exactly once before the slot is removed
  or another run begins.

~~~text
AgentSlot<H, T>
├── Resident {
│     agent: Agent<H, T>,
│     metadata: AgentSlotMetadata,
│   }
└── InFlight {
      stream: AgentStream<H, T>,
      metadata: AgentSlotMetadata,
      lifecycle: Running | Cancelling | Reaping,
    }
~~~

The invariant is:

~~~text
logical Agent exists
    => exactly one AgentSlot exists
    => exactly one of Resident or InFlight is true
~~~

`AgentManager` constructs and restores Agents but never owns live Agents.
There is no second Agent-owning registry or `AgentDirectory`.
`agents_overview()` is projected from retained slot metadata, including checked
out and cancelling Agents. SessionManager may aggregate these projections
across Sessions; a future directory cache must remain a rebuildable read model.

### Agent polling

- SessionManager owns a round-robin queue of live SessionActors. One manager
  poll gives each actor at most one opportunity to make progress before any
  actor receives another.
- Each SessionActor owns a round-robin queue of its active Agent slots. One
  actor poll advances at most one ready Agent, and a ready Agent is moved to the
  back of that Session's queue.
- This gives Sessions equal top-level polling opportunity regardless of how
  many Agents each Session owns. Agents within one Session share that
  Session's polling opportunity fairly.
- Fairness exists only at poll/yield boundaries. Synchronous blocking work in a
  poll blocks the sole OS thread and must remain bounded.
- `AgentStream` consumes and owns the checked-out `Agent`; there is no separate
  run/scheduler adapter. AgentSlot polls the stream directly. Normal items carry
  `Result<AgentEvent, AgentError>`, and one final internal item returns the
  Agent to its slot exactly once.

### Agent and BaseAgent

- `Agent<H, T>` is the concrete object created by `AgentManager`, stored in an
  `AgentSlot`, and checked out into an owned `AgentStream`. It is a small,
  non-polymorphic lifecycle wrapper around `BaseAgent<H, T>`; there is no
  `GenericAgent` or `dyn Agent` ownership layer.
- `Agent` owns only cross-task runtime semantics: its BaseAgent and transient
  detached-tool runs and completions. `BaseAgent` remains the single-task
  LLM/tool execution core; SessionActor remains the only message-queue owner.
- `Agent::into_stream(self, Message)` consumes the Agent and returns an owned
  `AgentStream` plus one independent `AgentHandle`. The stream emits turn
  brackets and BaseAgent progress, then returns the Agent. The handle provides
  interrupt, cancel, approval resolution, and an internal `dispatch(Message)`
  operation.
- `dispatch` accepts exactly one message only while Agent is idle between
  turns. It never queues a second message and never appends directly into a
  running BaseAgent task.
- Detached tools implement `DetachedToolHandler` and decide at runtime
  whether to settle synchronously via `DetachedTool::completed(output)` or to
  return an accepted receipt with an owned completion future via
  `DetachedTool::new(accepted, completion)`. When a completion is returned,
  BaseAgent moves the optional `ToolDetachHandle` through its internal stream
  into the Agent's transient runtime before consuming joined settlements. No
  runtime callback is installed in ToolSet, and neither handle is
  model-visible.
- If a detached completion arrives while BaseAgent is still running, Agent
  injects a marked continuation at the next safe BaseAgent iteration boundary
  and keeps the same Agent turn. If it arrives while BaseAgent is stopped,
  Agent opens a new `ToolCall`-origin turn. SessionActor only translates these
  brackets; it does not own, poll, join, or persist detached tool futures.
- Detached runs, ready completions, stream controls, and the single accepted
  between-turn dispatch inside a checked-out Agent are ephemeral. Cancel/drop
  discards them, and recovery never reconstructs their futures.
- BaseAgent has only `Running` or `Stopped(reason)`. While running, one
  `IterationLoop<P>` owns the linear `LLM stream -> ToolCalls boundary ->
  permission -> tool execution -> all-ID join` flow. Waiting for approval
  suspends the injected BaseAgent permission future; it is not a second Agent
  state machine.
- `BaseAgent::submit` accepts an Agent-private `AgentTask`: either an ordinary
  `Message` or a detached `ToolCompletion` carrying the original call identity.
  SessionActor and AgentSlot still dispatch only `Message`.
  BaseAgent returns a crate-private borrowing stream used only by Agent; there
  is no tick API, output sender, or second terminal-outcome protocol.
- Dropping that inner stream before terminal completion cancels the active task
  and leaves BaseAgent stopped. BaseAgent directly consumes the borrowed HTTP
  stream, updates its transcript, and yields its iteration/input/outcome
  protocol to Agent.
- After the LLM stream completes, `IterationLoop` emits the aggregate
  `IterationEvent::BeforeToolCalls` boundary and suspends until the owner polls again.
  It then continues directly into permission and execution; BaseAgent stores no
  duplicate tool-call substate. There is no `ToolCallObserver`, `ToolStartYield`,
  or hand-built observer barrier.
- BaseAgent accepts a new task through `submit` only while stopped. SessionActor
  owns cross-task message queuing; Agent only accepts one idle dispatch.
  `interrupt` requests a stop at the end of the current LLM/tool loop boundary;
  `cancel` wakes and cooperatively aborts current async work.
- `BaseAgent` owns only the generic run protocol and already assembled
  dependencies: type-erased transcript, `ToolSet`, `PermissionPolicy`, agent
  instruction, inherited context, `SharedApiManager` plus its Agent `ApiPurpose`,
  `Vec<Box<dyn ContextProvider>>`, and the transient `AgentEffectInbox` used to
  reduce typed tool effects.
- At the beginning of every LLM iteration, BaseAgent snapshots its current API
  config from `SharedApiManager`, drops the manager lock, and applies that
  config directly to its LLM client. BaseAgent retains no shadow copy of the
  applied config. Multiagent never resolves `ApiPurpose` or configures a BaseAgent
  LLM. Memory extraction and transcript compaction keep their own manager
  clones and dedicated usages.
- Concrete mode, conversation, profile, skill, and memory semantics live under
  `agent/context_providers`. In particular, the BaseAgent runtime neither
  recognizes Normal/Plan nor matches on mode-specific tools.
- Every Agent owns an independent `ReasoningEffortContextProvider` value. The
  durable Session setting is the default for future Agents and a Session-level
  update is fanned out through one typed queue per live Agent; providers do not
  share a mutable reasoning-effort source. Each provider creates and owns its
  receiver, returns only the sending handle to its AgentSlot, and drains its
  inbox when it contributes the next iteration's context.
- `ContextProvider` and transcript-facing traits are consumer-owned ports under
  `agent/base_agent`; `agent/context_providers` contains implementations only.
  The concrete `TranscriptStore<F>` binding lives at the filesystem-aware
  Manager boundary.
- Each component's durable DTO is defined beside that component:
  `AgentModeState` beside `AgentModeContextProvider`, and `ResumedState` beside
  `ResumeContextProvider`. `agent/context_providers/mod.rs` re-exports each
  provider together with its State DTO so consumers never depend on
  provider-internal module paths. The complete aggregate `AgentState` and its
  assembly sink live in `agent/base_agent/persistence.rs`; BaseAgent coordinates
  collection but does not interpret component fields.
- A ToolGroup that operates on provider-owned state is co-located with that
  provider (for example `context_providers/agent_mode/tools.rs`). Only pure Agent
  tool groups with no provider domain owner live under `agent/tools`, one group
  per file.
- `ResumeContextProvider` owns the optional, one-shot resume reminder and
  its `context_providers/resume/tools.rs` discovery group, which ToolSet offers
  only while it holds hidden tools. `tool_load` records
  accepted groups into the provider-owned `ResumedState` while the existing
  `ToolDiscoveryHandle` asks ToolSet to update its runtime visibility. After a
  restart, recorded groups are rendered into the one-shot reminder; they are
  not automatically loaded into the fresh ToolSet.
- Other pure ToolGroups are assembled directly into ToolSet by Manager; they
  are not wrapped in fake context providers merely to deliver an Agent effect.
- Manager creates one synchronous tool-to-Agent effect channel. BaseAgent owns
  its unique, non-cloneable `AgentEffectInbox`; pure tools and provider-owned
  tools receive clones of `AgentEffectEmitter`. `ContextProvider` has no generic
  reverse drain/message or configuration-update API; an provider that needs
  typed control owns its concrete inbox.
- Tools emit typed effects while they run; BaseAgent drains and reduces them
  only after the complete tool round. The channel mutex is held only for a
  bounded emit/drain operation and never across an `await`. More than one
  mutually exclusive task-boundary effect in a round fails deterministically.
- Each authoritative component owns its live recovery semantics: the mode
  provider owns mode and the resumed provider owns loaded-group recovery state.
  ToolSet retains only its existing runtime projection and has no persistence
  API.
- Tool execution and permission are separate. `ToolRunner::run` receives only
  an authorized batch and immediately returns the result streams
  `ToolJoinHandle` and optional `ToolDetachHandle`, without polling either.
  BaseAgent streams the detach handle to Agent before consuming joined
  settlements. The iteration tool round is generic over a statically
  dispatched `ToolPermissionPolicy`; `AllowAll` is the YOLO implementation,
  while BaseAgent injects the implementation that evaluates its configured
  policy, emits `ApprovalRequired`, and awaits its stream handle.
- SessionActor polls an entire `AgentStream`, not individual tool calls.
- `BaseAgent` does not own `SharedPersistence`, perform storage I/O, or depend
  on the filesystem type `F`.

## Identity

- `AgentId` and `ToolCallId` are distinct newtypes with different scopes.
- `AgentId` is globally unique within the persisted installation and is never
  reused. SessionManager owns its durable allocator and injects an allocation
  handle into SessionActor.
- `ToolCallId(u32)` identifies one call only inside one iteration. A fresh
  allocator starts at zero for every iteration and assigns IDs in provider call
  order. It is transient: it is never serialized, checkpointed, restored, or
  compared across iterations.
- The provider's string call ID remains separate. It is validated for presence
  and uniqueness within the response and is used only to correlate assistant
  tool calls with transcript tool-result messages.

## Construction and recovery

The logical owner selects Agent kind, lifecycle, baked policy, memory
visibility, tool filtering, context, and recovery policy, then asks
`AgentManager` to materialize the configured Agent. SessionActor currently
owns this path for the root; a future Multiagent owner uses the same Manager
API for workers.

`AgentManager<F, H, T>` is the sole concrete constructor. It supports two
entry paths that converge on one internal builder:

- `create`, which initializes a fresh recovery state;
- `resume_from`, which loads recovery state and canonical-store identities.

Manager uses claw-persistence and filesystem-backed component stores during
construction, but the resulting `Agent<H, T>` and its `BaseAgent<H, T>` retain
no filesystem or `SharedPersistence` dependency.
Manager does not choose Session, parentage, Multiagent graph, lifecycle, memory
visibility, or durability policy.

## Recovery state registration

`Agent` exposes the same synchronous, I/O-free durable state owned by its
BaseAgent:

~~~rust
struct AgentState {
    kind: String,
    mode: AgentMode,
    loaded_tool_groups: BTreeSet<String>,
    inflight_toolcalls: Vec<ToolCall>,
}

impl<H, T> Agent<H, T> {
    fn state(&self) -> &DurableState<AgentState>;
}
~~~

Every field of a materialized `AgentState` is present; the aggregate does not
use `Option` to represent component defaults. Manager creates or restores one
`DurableState<AgentState>` and injects clones of that handle into the
components that own those fields. Agent delegates the same state reference;
it does not build a second snapshot.

The persisted schema is versioned. Loaded tool groups use stable canonical
order. Provider tool calls that crossed the durable pre-execution boundary
remain until their transcript results are recorded. Conversation history is
absent because the canonical transcript reconstructs it. Iteration-local
`ToolCallId`, physical tool-executor state, active futures, and polling queues
are absent because they are transient.

Each Agent's BaseAgent owns one `DurableState<AgentState>` projection. BaseAgent
refreshes that projection from authoritative providers at iteration and terminal
boundaries. For a persistent root, AgentManager registers the same DurableState
with the Agent collection during create or restore; ephemeral Agents leave it
unregistered. Neither SessionActor nor RuntimeWorker borrows a checked-out
Agent for persistence.

RuntimeWorker calls the process-wide `SharedPersistence::maybe_persist()` boundary
after every top-level poll. It does not interpret AgentState or
SessionPersistentState. SessionActor authorizes permanent Agent removal only
after physical ownership has returned, drops live component handles, and then
calls AgentManager to remove the Agent record and transcript.

### Tool-call identity boundary

At the start of each iteration, `IterationLoop` constructs a fresh
`ToolCallIdAllocator`. After validating every provider call ID, it assigns local
numeric IDs in response order. Permission decisions, approval correlation, and
the iteration result collector use those local IDs. Transcript messages use the
provider IDs. Neither identity is added to `AgentState`; a future durable
side-effect journal, if required, must define a separate durable invocation ID
rather than changing the scope of `ToolCallId`.

## Canonical and transient state

- Durable `SessionPersistentState` locates the root Agent record and carries
  only Session-owned recovery metadata.
- Agent states, transcripts, profiles, and long-term memory are
  separate canonical stores; snapshots do not duplicate transcript contents.
- `AgentStream`, actor polling queues/readiness, active LLM/tool futures, Wakers,
  detached-tool futures/completions, an accepted idle Agent dispatch, checkout
  state, and checkpoint waiters are transient.
- After a crash, Manager reconstructs Agents from durable recovery state and
  canonical stores. It never restores a physical future or checkout.
- Agent, tool, LLM, and persistence failures are outcomes. They cannot destroy
  the global loop or lose Agent ownership.

## Session stream

- Opening a Session returns parallel `SessionControl` and `SessionStream`
  values. SessionStream owns the single event receiver; SessionControl is the
  cloneable command capability for concurrent writers.
- `append(Message)` only appends to the SessionActor's FIFO inbox. It does not
  poll the Agent and does not wait for the resulting turn to finish.
- SessionActor starts a resident root by moving it into its slot-owned
  `AgentStream`. If that Agent remains checked out for detached work after a
  turn ends, SessionActor removes exactly one message from its FIFO only when
  the Agent's control capability accepts an idle dispatch. A busy rejection
  leaves the message at the front of the Session inbox. Agent contains no
  second message queue, and SessionActor never mutates BaseAgent's active task.
- `interrupt` affects the current Agent turn. `cancel` ends the checked-out
  Agent stream and discards its transient detached runtime. Neither operation
  removes messages still waiting in the SessionActor inbox. Queue ownership and
  append semantics never enter BaseAgent.
- `close` and permanent Session deletion cancel the active stream and discard the
  Session inbox. Deletion waits for physical Agent return before removing the
  slot or its durable record.
- Dropping `SessionStream` sends a non-blocking close request so its exclusive
  lease cannot strand the Session. Explicit `close().await` is the synchronization
  point when a caller must wait for Agent return.
- SessionActor maps Agent events into Session events, owns input-request
  correlation, mutates its injected `DurableState<SessionPersistentState>`,
  and manages Agent lifecycle through AgentManager. SessionManager owns the
  Session record lifecycle. SessionActor polls AgentStream only through the
  owning AgentSlot and never polls Agent or BaseAgent directly.

## Multiagent

- Multiagent is an optional tool/domain component, not a physical Agent owner
  or polling loop.
- It owns graph policy, parent/child relationships, readiness, joins,
  follow-up/delete/cancel semantics, and timeout policy.
- It has no dependency on `BaseAgent`, `AgentStream`, `AgentSlot`,
  `AgentManager`, `SessionActor`, or `SessionId`.
- A `MultiagentBridge` transports typed commands and correlated results.
  Multiagent validates domain intent and emits typed effects; SessionActor
  executes accepted physical effects without reimplementing graph policy.
- Root and worker construction use the same SessionActor assembly path and
  Manager constructor with explicit policy inputs.

## Memory components

- Memory uses `ContextProvider` to decouple from concrete Agent ownership.
- Each Agent sees its own transcript and conversation-history projection unless
  explicit spawn-time context is provided.
- Transcript implementations may be durable or in-memory and provide the
  fallible checkpoint used for tool settlement.
- Profiles, identity files, skills, and long-term-memory stores remain separate
  canonical components with explicit visibility and mutation policy.
- Workers do not automatically see parent or sibling transcripts. Baked policy
  filters inherited tools and write capabilities.

## Runtime dataflow

~~~text
external command
→ AgentRuntime ingress
→ RuntimeWorker command routing
→ SessionManager lifecycle routing
→ SessionActor mailbox
→ SessionActor command handling
→ optional Multiagent command/effects
→ SessionActor asks AgentManager to materialize Agent
→ SessionActor checks out Agent from AgentSlot
→ SessionActor fair active-Agent sweep
→ Agent turn/detached-tool stream events or terminal completion
→ RuntimeWorker services the global persistence flush boundary
→ SessionActor restores AgentSlot before applying terminal outcome
→ Session event stream
~~~

RuntimeWorker rotates across command ingress and SessionManager work.
`SessionManager::poll_actors` gives every currently live SessionActor at most
one progress result before revisiting an actor. Each SessionActor independently
gives every active AgentSlot at most one poll before revisiting a slot.
Persistence is serviced after every top-level worker poll.

## Module dependency direction

~~~text
runtime
├── AgentRuntime
├── RuntimeWorker
├── session
└── persistence flush boundary

session
├── SessionManager
├── SessionActor
├── AgentManager and Agent types
├── AgentSlot and AgentStream polling
├── memory
└── multiagent port/domain

multiagent
└── domain protocol and bridge port

agent runtime
├── context providers
└── tool interfaces
~~~

Forbidden reverse dependencies:

- session must not depend on runtime;
- multiagent must not depend on physical Agent or session types;
- Agent/BaseAgent and the Agent iteration loop must not depend on session,
  multiagent domain state, `SessionManager`, `SharedPersistence`, or filesystem
  type `F`.

There is no top-level `orchestrator` module. A future physical coordinator for
the optional Multiagent feature belongs at `multiagent::orchestrator`; it is a
Multiagent domain component, not the process runtime root.
