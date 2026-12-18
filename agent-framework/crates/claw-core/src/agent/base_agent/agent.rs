use std::sync::Arc;

use claw_api::{ClawApiAsync, RetryPolicy, ToolCall};
use claw_context::{Block, BlockKind, Context};
use claw_interface::http::StreamingHttp;
use claw_interface::{ClawHttp, ClawTimer};
use claw_memory::{AssistantFragment, AssistantHandle, Transcript, TurnHandle};
use claw_permission::{PermissionDecision, PermissionPolicy, PermissionRequest};
use claw_persistence::DurableState;
use claw_tool::{ToolExecutionContext, ToolSet};
use claw_utils::stream::StreamPart;
use futures_lite::StreamExt as _;
use getset::Getters;
use tracing::Instrument as _;

use crate::config::{ApiPurpose, SharedApiManager};
use crate::Message;

use super::context_provider::ContextProvider;
use super::effect::{AgentEffect, AgentEffectInbox};
use super::iteration_loop::{
    IterationEvent, IterationIdAllocator, IterationLoop, IterationLoopError, IterationLoopEvent,
    LlmStep, ToolAuthorization, ToolPermission, ToolPermissionPolicy, ToolPermissionRequest,
};
use super::stream::{
    AgentCompletion, AgentError, AgentInputRequest, AgentIterationEvent, AgentOutcome,
    AgentSubmitError, ApprovalOutcome, BaseAgentEvent, BaseAgentStream, RunControl,
};
use super::{BaseAgentState, TurnLifecycle};

/// All construction-time dependencies for one fully assembled BaseAgent.
pub(in crate::agent) struct BaseAgentConfig {
    pub(in crate::agent) state: DurableState<BaseAgentState>,
    pub(in crate::agent) transcript: Box<dyn Transcript>,
    pub(in crate::agent) agent_instruction: Block<'static>,
    pub(in crate::agent) inherited_context: Vec<Block<'static>>,
    pub(in crate::agent) context_providers: Vec<Box<dyn ContextProvider>>,
    pub(in crate::agent) api_manager: SharedApiManager,
    pub(in crate::agent) api_purpose: ApiPurpose,
    pub(in crate::agent) tools: ToolSet,
    pub(in crate::agent) effect_inbox: AgentEffectInbox,
    pub(in crate::agent) permission_policy: Arc<dyn PermissionPolicy>,
    pub(in crate::agent) retry_policy: RetryPolicy,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum StopReason {
    Ready,
    Completed,
    Interrupted,
    Cancelled,
    Failed,
}

enum RunState {
    Running,
    Stopped(StopReason),
}

enum IterationCompletion {
    Response(String),
    Tools,
    Interrupted,
    Cancelled,
}

/// One configured Agent and its complete single-Agent state machine.
#[derive(Getters)]
pub(crate) struct BaseAgent<H: ClawHttp, Timer: ClawTimer> {
    state: DurableState<BaseAgentState>,
    llm: ClawApiAsync<H, Timer>,
    api_manager: SharedApiManager,
    api_purpose: ApiPurpose,
    retry_policy: RetryPolicy,
    transcript: Box<dyn Transcript>,
    active_turn: Option<TurnHandle>,
    tools: ToolSet,
    effect_inbox: AgentEffectInbox,
    permission_policy: Arc<dyn PermissionPolicy>,
    #[getset(get = "pub(crate)")]
    context: Context,
    run_state: RunState,
    iteration_id_allocator: IterationIdAllocator,
    context_providers: Vec<Box<dyn ContextProvider>>,
}

impl<H: ClawHttp + StreamingHttp, Timer: ClawTimer> BaseAgent<H, Timer> {
    pub(in crate::agent) fn build(config: BaseAgentConfig) -> Result<Self, claw_tool::ToolSetError>
    where
        H: Default,
        Timer: Default,
    {
        let mut tools = config.tools;
        for provider in &config.context_providers {
            if let Some(group) = provider.tools() {
                tools.add_group(group)?;
            }
        }

        let mut context = Context::new();
        for block in &config.inherited_context {
            context.with(block.clone());
        }
        context.with(config.agent_instruction);

        Ok(Self {
            state: config.state,
            llm: ClawApiAsync::new(H::default(), Timer::default()),
            api_manager: config.api_manager,
            api_purpose: config.api_purpose,
            retry_policy: config.retry_policy,
            transcript: config.transcript,
            active_turn: None,
            tools,
            effect_inbox: config.effect_inbox,
            permission_policy: config.permission_policy,
            context,
            run_state: RunState::Stopped(StopReason::Ready),
            iteration_id_allocator: IterationIdAllocator::new(),
            context_providers: config.context_providers,
        })
    }

    /// Submit one message and borrow this Agent exclusively until its progress
    /// stream is dropped or reaches a terminal item.
    pub(crate) fn submit(
        &mut self,
        message: Message,
        tool_context: Option<ToolExecutionContext>,
    ) -> Result<BaseAgentStream<'_>, AgentSubmitError> {
        self.begin(message)?;

        let control = BaseAgentStream::control();
        let stream = self.run_stream(control.clone(), tool_context);
        Ok(BaseAgentStream::new(stream, control))
    }

    fn run_stream(
        &mut self,
        control: RunControl,
        tool_context: Option<ToolExecutionContext>,
    ) -> impl futures_core::Stream<Item = Result<BaseAgentEvent, AgentError>> + '_ {
        ActiveRunGuard::new(self).into_stream(control, tool_context)
    }

    fn begin(&mut self, message: Message) -> Result<(), AgentSubmitError> {
        let RunState::Stopped(previous) = self.run_state else {
            return Err(AgentSubmitError::Running);
        };
        log::debug!("Agent message accepted: previous_state={previous:?}");
        tracing::debug!(name: "agent_message_accepted", previous = ?previous);
        self.iteration_id_allocator = IterationIdAllocator::new();
        let turn = self.transcript.open_turn()?;
        {
            let mut user = turn.user()?;
            user.append(message.as_str());
        }
        self.active_turn = Some(turn);
        self.run_state = RunState::Running;
        Ok(())
    }

    fn reduce_iteration(
        &mut self,
        result: Result<IterationCompletion, AgentError>,
        control: &RunControl,
    ) -> Result<Option<BaseAgentEvent>, AgentError> {
        Ok(match result? {
            IterationCompletion::Response(text) => {
                if self.apply_continuations(control)? {
                    return Ok(None);
                }
                self.commit_active_turn()?;
                self.stop(StopReason::Completed);
                Some(BaseAgentEvent::Finished(AgentOutcome::Completed(
                    AgentCompletion::Streamed(text),
                )))
            }
            IterationCompletion::Tools => {
                if let Some(event) = self.reduce_agent_effects()? {
                    return Ok(Some(event));
                }
                if control.take_interrupt() {
                    self.abandon_open_task();
                    self.stop(StopReason::Interrupted);
                    return Ok(Some(BaseAgentEvent::Finished(AgentOutcome::Interrupted)));
                }
                None
            }
            IterationCompletion::Interrupted => {
                self.abandon_open_task();
                self.stop(StopReason::Interrupted);
                Some(BaseAgentEvent::Finished(AgentOutcome::Interrupted))
            }
            IterationCompletion::Cancelled => {
                self.abandon_open_task();
                self.stop(StopReason::Cancelled);
                Some(BaseAgentEvent::Finished(AgentOutcome::Cancelled))
            }
        })
    }

    fn reduce_agent_effects(&mut self) -> Result<Option<BaseAgentEvent>, AgentError> {
        let mut effects = self.effect_inbox.drain();
        if effects.len() > 1 {
            let count = effects.len();
            log::error!("Agent effect conflict: count={count}");
            tracing::error!(name: "agent_effect_conflict", count = count as u64);
            return Err(AgentError::ConflictingEffects { count });
        }
        effects
            .pop()
            .map(|effect| self.reduce_tool_effect(effect))
            .transpose()
    }

    fn reduce_tool_effect(&mut self, effect: AgentEffect) -> Result<BaseAgentEvent, AgentError> {
        let message = match effect {
            AgentEffect::Finish { final_message } => {
                self.finish_effect_assistant(&final_message)?;
                self.commit_active_turn()?;
                self.stop(StopReason::Completed);
                final_message
            }
            AgentEffect::Yield { message } => {
                self.finish_effect_assistant(&message)?;
                self.commit_active_turn()?;
                self.stop(StopReason::Completed);
                message
            }
        };
        Ok(BaseAgentEvent::Finished(AgentOutcome::Completed(
            AgentCompletion::EffectOutput(message),
        )))
    }

    fn apply_continuations(&mut self, control: &RunControl) -> Result<bool, AgentError> {
        let continuations = control.take_continuations();
        if continuations.is_empty() {
            return Ok(false);
        }
        let turn = self
            .active_turn
            .as_mut()
            .ok_or(AgentError::StateInvariant)?;
        for message in continuations {
            let mut user = turn.user()?;
            user.append(message.as_str());
        }
        Ok(true)
    }

    fn fail(&mut self, error: AgentError) -> AgentError {
        self.abandon_open_task();
        self.stop(StopReason::Failed);
        error
    }

    fn finish_effect_assistant(&mut self, message: &str) -> Result<(), AgentError> {
        let turn = self
            .active_turn
            .as_mut()
            .ok_or(AgentError::StateInvariant)?;
        let mut assistant = turn.assistant()?;
        assistant.append(AssistantFragment::Content(message));
        Ok(())
    }

    fn commit_active_turn(&mut self) -> Result<(), AgentError> {
        drop(self.active_turn.take().ok_or(AgentError::StateInvariant)?);
        Ok(())
    }

    async fn prepare_provider_context(&mut self) -> Result<(), AgentError> {
        for provider in &mut self.context_providers {
            provider
                .prepare(self.transcript.as_ref())
                .await
                .map_err(AgentError::ContextProvider)?;
        }
        Ok(())
    }

    fn render_provider_context(&mut self) -> Result<serde_json::Value, AgentError> {
        let mut sink = self.context.sink();
        for provider in &mut self.context_providers {
            provider
                .contribute(&mut sink)
                .map_err(AgentError::ContextProvider)?;
        }
        Ok(sink.into_history())
    }

    fn refresh_llm_config(&mut self) {
        let config = self
            .api_manager
            .read()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
            .get_api(self.api_purpose);
        if let Some(config) = config {
            if self.llm.set_config(config).is_err() {
                log::error!("invalid LLM configuration for {:?}", self.api_purpose);
                tracing::error!(name: "llm_config_invalid", purpose = ?self.api_purpose);
            }
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ContentPhase {
    Reasoning,
    Output,
    Ended,
}

#[derive(Default)]
struct AssistantDraft {
    output: String,
    response: Option<String>,
}

/// BaseAgent's consuming half of an iteration.
///
/// It is deliberately the only place that knows both transcript semantics and
/// owner-facing progress semantics: each stream part is incorporated into the
/// active turn before the corresponding progress item is forwarded.
struct IterationConsumer<'a> {
    turn: &'a TurnHandle,
    assistant: Option<AssistantHandle<'a>>,
    draft: AssistantDraft,
    phase: ContentPhase,
    assistant_finished: bool,
    saw_tool_calls: bool,
}

impl<'a> IterationConsumer<'a> {
    fn new(turn: &'a TurnHandle) -> Result<Self, AgentError> {
        let assistant = turn.assistant()?;
        Ok(Self {
            turn,
            assistant: Some(assistant),
            draft: AssistantDraft::default(),
            phase: ContentPhase::Reasoning,
            assistant_finished: false,
            saw_tool_calls: false,
        })
    }

    /// Apply one reasoning part before returning the matching owner-facing item.
    fn consume_reasoning(&mut self, part: StreamPart<String>) -> Option<StreamPart<String>> {
        debug_assert!(!self.assistant_finished);
        match part {
            StreamPart::Delta(fragment) => {
                debug_assert_eq!(self.phase, ContentPhase::Reasoning);
                if let Some(assistant) = self.assistant.as_mut() {
                    assistant.append(AssistantFragment::Reasoning(&fragment));
                }
                (!fragment.is_empty()).then_some(StreamPart::Delta(fragment))
            }
            StreamPart::End => {
                debug_assert_eq!(self.phase, ContentPhase::Reasoning);
                self.phase = ContentPhase::Output;
                Some(StreamPart::End)
            }
        }
    }

    /// Apply one output part to the transcript before returning it.
    fn consume_output(
        &mut self,
        part: StreamPart<String>,
    ) -> Result<StreamPart<String>, AgentError> {
        debug_assert!(!self.assistant_finished);
        match part {
            StreamPart::Delta(fragment) => {
                debug_assert_eq!(self.phase, ContentPhase::Output);
                if let Some(assistant) = self.assistant.as_mut() {
                    assistant.append(AssistantFragment::Content(&fragment));
                }
                self.draft.output.push_str(&fragment);
                Ok(StreamPart::Delta(fragment))
            }
            StreamPart::End => {
                debug_assert_eq!(self.phase, ContentPhase::Output);
                self.phase = ContentPhase::Ended;
                Ok(StreamPart::End)
            }
        }
    }

    fn finish_content(&mut self) -> Vec<AgentIterationEvent> {
        let mut progress = Vec::with_capacity(2);
        if self.phase == ContentPhase::Reasoning {
            progress.push(AgentIterationEvent::Reasoning(StreamPart::End));
            self.phase = ContentPhase::Output;
        }
        if self.phase == ContentPhase::Output {
            progress.push(AgentIterationEvent::Output(StreamPart::End));
            self.phase = ContentPhase::Ended;
        }
        progress
    }

    fn finish_iteration(&mut self) -> Result<IterationCompletion, AgentError> {
        self.finish_assistant(&[])?;
        if self.saw_tool_calls {
            Ok(IterationCompletion::Tools)
        } else {
            self.draft
                .response
                .take()
                .filter(|message| !message.is_empty())
                .map(IterationCompletion::Response)
                .ok_or(AgentError::MalformedAssistantMessage)
        }
    }

    fn finish_assistant(&mut self, calls: &[ToolCall]) -> Result<(), AgentError> {
        if self.assistant_finished {
            return Ok(());
        }
        let tool_calls = calls
            .iter()
            .map(|call| {
                serde_json::json!({
                    "id": call.id,
                    "type": "function",
                    "function": {
                        "name": call.name,
                        "arguments": call.arguments_json,
                    },
                })
            })
            .collect::<Vec<_>>();
        self.saw_tool_calls = !tool_calls.is_empty();
        self.draft.response = tool_calls.is_empty().then(|| self.draft.output.clone());
        if let Some(mut assistant) = self.assistant.take() {
            for tool_call in tool_calls {
                assistant.append(AssistantFragment::ToolCall(tool_call));
            }
        }
        self.assistant_finished = true;
        Ok(())
    }
}

impl<H: ClawHttp, Timer: ClawTimer> BaseAgent<H, Timer> {
    pub(in crate::agent) fn state(&self) -> &DurableState<BaseAgentState> {
        &self.state
    }

    pub(crate) fn is_stopped(&self) -> bool {
        matches!(self.run_state, RunState::Stopped(_))
    }

    fn stop(&mut self, reason: StopReason) {
        self.run_state = RunState::Stopped(reason);
        for provider in &mut self.context_providers {
            provider.on_turn_lifecycle(TurnLifecycle::Ended);
        }
    }

    fn abandon_open_task(&mut self) {
        self.effect_inbox.clear();
        if let Some(mut turn) = self.active_turn.take() {
            turn.abandon();
        }
    }
}

struct BaseAgentPermissionPolicy<'a> {
    policy: &'a dyn PermissionPolicy,
    control: &'a RunControl,
}

impl ToolPermissionPolicy for BaseAgentPermissionPolicy<'_> {
    fn authorize<'a>(&'a self, request: ToolPermissionRequest<'_>) -> ToolAuthorization<'a> {
        match self
            .policy
            .evaluate(&PermissionRequest::new(request.action))
        {
            PermissionDecision::Allow => ToolAuthorization::Allow,
            PermissionDecision::Deny { reason } => ToolAuthorization::Deny(reason),
            PermissionDecision::Ask { reason } => {
                let tool_call_id = request.tool_call_id;
                let activate_control = self.control;
                let decision_control = self.control;
                ToolAuthorization::Pending {
                    reason,
                    activate: Box::new(move || activate_control.begin_approval(tool_call_id)),
                    permission: Box::pin(async move {
                        match decision_control.approval().await {
                            ApprovalOutcome::Decision(decision) => match decision {
                                super::stream::ApprovalDecision::Approved => ToolPermission::Allow,
                                super::stream::ApprovalDecision::Rejected(reason) => {
                                    ToolPermission::Deny(reason)
                                }
                            },
                            ApprovalOutcome::Interrupted => ToolPermission::Interrupted,
                            ApprovalOutcome::Cancelled => ToolPermission::Cancelled,
                        }
                    }),
                }
            }
        }
    }
}

/// Restores BaseAgent's stopped-state invariant if its borrowing stream is
/// dropped before producing a terminal event or error.
struct ActiveRunGuard<'a, H: ClawHttp, Timer: ClawTimer> {
    agent: &'a mut BaseAgent<H, Timer>,
}

impl<'a, H, Timer> ActiveRunGuard<'a, H, Timer>
where
    H: ClawHttp + StreamingHttp,
    Timer: ClawTimer,
{
    fn new(agent: &'a mut BaseAgent<H, Timer>) -> Self {
        Self { agent }
    }

    fn into_stream(
        self,
        control: RunControl,
        tool_context: Option<ToolExecutionContext>,
    ) -> impl futures_core::Stream<Item = Result<BaseAgentEvent, AgentError>> + 'a {
        async_stream::stream! {
            'agent_run: loop {
                if !matches!(self.agent.run_state, RunState::Running) {
                    yield Err(self.agent.fail(AgentError::StateInvariant));
                    break;
                }
                if control.take_interrupt() {
                    self.agent.abandon_open_task();
                    self.agent.stop(StopReason::Interrupted);
                    yield Ok(BaseAgentEvent::Finished(AgentOutcome::Interrupted));
                    break;
                }

                if let Err(error) = self.agent.apply_continuations(&control) {
                    yield Err(self.agent.fail(error));
                    break;
                }

                let iteration_id = self.agent.iteration_id_allocator.next();
                self.agent.refresh_llm_config();
                if self.agent.active_turn.is_none() {
                    yield Err(self.agent.fail(AgentError::StateInvariant));
                    break;
                }

                let provider_count = self.agent.context_providers.len() as u64;
                let prepare_span = tracing::info_span!(
                    "iteration.prepare",
                    run.iteration = %iteration_id,
                    provider_count,
                );
                if let Err(error) = self.agent
                    .prepare_provider_context()
                    .instrument(prepare_span.clone())
                    .await
                {
                    yield Err(self.agent.fail(error));
                    break;
                }

                let render_span = prepare_span
                    .in_scope(|| tracing::info_span!("context.render", provider_count));
                let history = match render_span
                    .in_scope(|| self.agent.render_provider_context())
                {
                    Ok(history) => history,
                    Err(error) => {
                        yield Err(self.agent.fail(error));
                        break 'agent_run;
                    }
                };
                let result = 'run_iteration: {
                    let tools = match render_span.in_scope(|| self.agent.tools.begin()) {
                    Ok(tools) => tools,
                    Err(error) => {
                        yield Err(self.agent.fail(AgentError::from(
                            IterationLoopError::from(error),
                        )));
                        break 'agent_run;
                    }
                    };
                    render_span.in_scope(|| {
                        self.agent
                            .context
                            .with(Block::new(
                                BlockKind::StaticTools,
                                tools.static_context(),
                            ))
                            .with(Block::new(
                                BlockKind::DeferredTools,
                                tools.deferred_context(),
                            ))
                            .with_reminder(
                                BlockKind::ToolReminder,
                                Some(tools.reminders()),
                            );
                    });

                    let context = render_span.in_scope(|| self.agent.context.request(&history));
                    let step = LlmStep {
                        iteration_id,
                        system_prompt: context.system(),
                        messages: context.history(),
                        reminders: context.reminders(),
                        tools: &tools,
                    };
                    drop(render_span);
                    drop(prepare_span);

                    let Some(turn) = self.agent.active_turn.as_mut() else {
                        yield Err(self.agent.fail(AgentError::StateInvariant));
                        break 'agent_run;
                    };
                    let mut consumer = match IterationConsumer::new(turn) {
                        Ok(consumer) => consumer,
                        Err(error) => break 'run_iteration Err(error),
                    };
                    let permission = BaseAgentPermissionPolicy {
                        policy: self.agent.permission_policy.as_ref(),
                        control: &control,
                    };
                    let mut iteration = Box::pin(IterationLoop {
                        llm: &mut self.agent.llm,
                        control: &control,
                        permission: &permission,
                        retry: self.agent.retry_policy,
                        tool_context,
                    }
                    .run(step));
                    let iteration_span = tracing::info_span!(
                        "iteration_loop",
                        run.iteration = %iteration_id,
                    );

                    yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                        AgentIterationEvent::Started(iteration_id),
                    )));

                    let mut result = None;
                    let mut tool_results_ended = false;
                    while let Some(item) = iteration
                        .next()
                        .instrument(iteration_span.clone())
                        .await
                    {
                    let event = match item {
                        Ok(event) => event,
                        Err(error) => {
                            result = Some(Err(AgentError::from(error)));
                            break;
                        }
                    };
                    match event {
                        IterationLoopEvent::Iteration(IterationEvent::Reasoning(part)) => {
                            if let Some(part) = consumer.consume_reasoning(part) {
                                yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                                    AgentIterationEvent::Reasoning(part),
                                )));
                            }
                        }
                        IterationLoopEvent::Iteration(IterationEvent::Output(part)) => {
                            match consumer.consume_output(part) {
                                Ok(part) => yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                                    AgentIterationEvent::Output(part),
                                ))),
                                Err(error) => {
                                    result = Some(Err(error));
                                    break;
                                }
                            }
                        }
                        #[cfg(feature = "cache_profile")]
                        IterationLoopEvent::Iteration(IterationEvent::Usage(usage)) => {
                            yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                                AgentIterationEvent::Usage(usage),
                            )));
                        }
                        IterationLoopEvent::Iteration(IterationEvent::BeforeToolCalls(calls)) => {
                            for event in consumer.finish_content() {
                                yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(event)));
                            }
                            if let Err(error) = consumer.finish_assistant(&calls) {
                                result = Some(Err(error));
                                break;
                            }
                            self.agent
                                .state
                                .get_mut()
                                .record_inflight_toolcalls(calls);
                            futures_lite::future::yield_now().await;
                        }
                        IterationLoopEvent::Iteration(IterationEvent::ToolStarted(call)) => {
                            yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                                AgentIterationEvent::ToolStarted(call),
                            )));
                        }
                        IterationLoopEvent::Iteration(IterationEvent::ToolResult(part)) => {
                            match part {
                                StreamPart::Delta((call, output)) => {
                                    if tool_results_ended {
                                        result = Some(Err(AgentError::StateInvariant));
                                        break;
                                    }
                                    match consumer.turn.tool(&call.id, !output.ok) {
                                        Ok(mut tool) => tool.append(&output.content),
                                        Err(error) => {
                                            result = Some(Err(AgentError::from(error)));
                                            break;
                                        }
                                    }
                                    self.agent
                                        .state
                                        .get_mut()
                                        .remove_inflight_toolcall(&call.id);
                                    yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                                        AgentIterationEvent::ToolResult(StreamPart::Delta((
                                            call,
                                            output,
                                        ))),
                                    )));
                                }
                                StreamPart::End => {
                                    if tool_results_ended {
                                        result = Some(Err(AgentError::StateInvariant));
                                        break;
                                    }
                                    for event in consumer.finish_content() {
                                        yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(event)));
                                    }
                                    if let Err(error) = consumer.finish_assistant(&[]) {
                                        result = Some(Err(error));
                                        break;
                                    }
                                    tool_results_ended = true;
                                    yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                                        AgentIterationEvent::ToolResult(StreamPart::End),
                                    )));
                                }
                            }
                        }
                        IterationLoopEvent::Detached(handle) => {
                            yield Ok(BaseAgentEvent::Detached(handle));
                        }
                        IterationLoopEvent::ApprovalRequired {
                            tool_call_id,
                            tool_call,
                            reason,
                        } => {
                            yield Ok(BaseAgentEvent::InputRequired(AgentInputRequest::Approval {
                                tool_call_id,
                                tool_call,
                                reason,
                            }));
                        }
                        IterationLoopEvent::Interrupted => {
                            result = Some(Ok(IterationCompletion::Interrupted));
                            break;
                        }
                        IterationLoopEvent::Cancelled => {
                            result = Some(Ok(IterationCompletion::Cancelled));
                            break;
                        }
                    }
                    }

                    for event in consumer.finish_content() {
                        yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(event)));
                    }
                    if !tool_results_ended {
                        yield Ok(BaseAgentEvent::Iteration(StreamPart::Delta(
                            AgentIterationEvent::ToolResult(StreamPart::End),
                        )));
                    }
                    result.unwrap_or_else(|| consumer.finish_iteration())
                };

                yield Ok(BaseAgentEvent::Iteration(StreamPart::End));

                match self.agent.reduce_iteration(result, &control) {
                    Ok(Some(event @ BaseAgentEvent::Finished(_))) => {
                        yield Ok(event);
                        break;
                    }
                    Ok(Some(event)) => yield Ok(event),
                    Ok(None) => {}
                    Err(error) => {
                        yield Err(self.agent.fail(error));
                        break;
                    }
                }
            }
        }
    }
}

impl<H: ClawHttp, Timer: ClawTimer> Drop for ActiveRunGuard<'_, H, Timer> {
    fn drop(&mut self) {
        if self.agent.is_stopped() {
            return;
        }
        self.agent.abandon_open_task();
        self.agent.stop(StopReason::Cancelled);
    }
}

#[cfg(test)]
#[allow(clippy::expect_used, clippy::indexing_slicing)]
mod tests {
    use claw_interface::MemFs;
    use claw_memory::TranscriptStore;
    use serde_json::json;

    use super::*;

    #[test]
    fn streamed_output_reaches_the_transcript_before_progress() {
        let transcript = TranscriptStore::<MemFs>::new(Arc::new(MemFs::new()), 1, "/transcript")
            .expect("in-memory transcript opens");
        let turn = transcript.open_turn().expect("turn opens");
        {
            let mut user = turn.user().expect("user message opens");
            user.append("hello");
        }

        let mut consumer = IterationConsumer::new(&turn).expect("assistant message opens");
        let mut actual = vec![AgentIterationEvent::Reasoning(
            consumer
                .consume_reasoning(StreamPart::End)
                .expect("reasoning end is visible"),
        )];
        let first = consumer
            .consume_output(StreamPart::Delta("Hel".to_owned()))
            .expect("output fragment appends");
        assert_eq!(assistant_content(&transcript).as_deref(), Some("Hel"));
        actual.push(AgentIterationEvent::Output(first));
        let second = consumer
            .consume_output(StreamPart::Delta("lo".to_owned()))
            .expect("output fragment appends");
        assert_eq!(assistant_content(&transcript).as_deref(), Some("Hello"));
        actual.push(AgentIterationEvent::Output(second));
        actual.push(AgentIterationEvent::Output(
            consumer
                .consume_output(StreamPart::End)
                .expect("output ends"),
        ));
        actual.extend(consumer.finish_content());
        let completion = consumer.finish_iteration();
        drop(consumer);

        assert!(matches!(
            completion.expect("iteration is valid"),
            IterationCompletion::Response(text) if text == "Hello"
        ));
        assert_eq!(
            actual,
            vec![
                AgentIterationEvent::Reasoning(StreamPart::End),
                AgentIterationEvent::Output(StreamPart::Delta("Hel".to_owned())),
                AgentIterationEvent::Output(StreamPart::Delta("lo".to_owned())),
                AgentIterationEvent::Output(StreamPart::End),
            ]
        );
        drop(turn);
    }

    #[test]
    fn assistant_draft_preserves_reasoning_text_and_tool_calls() {
        let transcript = TranscriptStore::<MemFs>::new(Arc::new(MemFs::new()), 2, "/transcript")
            .expect("in-memory transcript opens");
        let turn = transcript.open_turn().expect("turn opens");
        {
            let mut user = turn.user().expect("user message opens");
            user.append("hello");
        }
        let mut consumer = IterationConsumer::new(&turn).expect("assistant message opens");
        consumer.consume_reasoning(StreamPart::Delta("think".to_owned()));
        consumer.consume_reasoning(StreamPart::End);
        consumer
            .consume_output(StreamPart::Delta("answer".to_owned()))
            .expect("output appends");
        consumer
            .consume_output(StreamPart::End)
            .expect("output ends");
        consumer
            .finish_assistant(&[ToolCall {
                id: "call-1".to_owned(),
                name: "search".to_owned(),
                arguments_json: r#"{"query":"rust"}"#.to_owned(),
            }])
            .expect("assistant finishes");
        assert!(matches!(
            consumer.finish_iteration().expect("iteration finishes"),
            IterationCompletion::Tools
        ));
        drop(consumer);

        let turns = transcript.turns();
        assert_eq!(
            turns.last().expect("open turn is visible").messages[1],
            json!({
                "role": "assistant",
                "content": "answer",
                "reasoning_content": "think",
                "tool_calls": [{
                    "id": "call-1",
                    "type": "function",
                    "function": {
                        "name": "search",
                        "arguments": r#"{"query":"rust"}"#,
                    },
                }],
            })
        );
        drop(turn);
    }

    fn assistant_content(transcript: &TranscriptStore<MemFs>) -> Option<String> {
        let turns = transcript.turns();
        let assistant = turns.last()?.messages.get(1)?;
        assistant.get("content")?.as_str().map(str::to_owned)
    }
}
