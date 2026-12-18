//! One FIFO for pre-dispatch tool approvals and operations reached during a tool.
//! Only ordinary tool approvals use the natural-language resolver.

use core::future::Future;
use core::pin::Pin;
use core::task::{Context, Poll};
use std::collections::VecDeque;
use std::hash::{BuildHasher, RandomState};
use std::rc::Rc;
use std::sync::Arc;

use claw_api::{ChatError, InitError, ToolCall};
use claw_permission::{
    Action, PermissionDecision, PermissionLevel, PermissionPolicy, PermissionRequest, RiskClass,
};
use claw_tool::ToolSetError;
use tracing::Instrument as _;

use crate::agent::{AgentId, ApprovalDecision, ToolCallId};

use super::{InputRequestId, InputRequestKind};
use crate::Message;

mod llm;

fn can_request_operation(level: PermissionLevel, call: &ToolCall) -> bool {
    let action = Action::new(&call.name, RiskClass::Critical);
    matches!(
        level.evaluate(&PermissionRequest::new(&action)),
        PermissionDecision::Ask { .. }
    )
}

pub(super) use llm::LlmApprovalResolver;

pub(super) type ApprovalFuture =
    Pin<Box<dyn Future<Output = Result<ApprovalDecision, ApprovalResolverError>>>>;

pub(super) trait ApprovalResolver {
    async fn resolve(
        self: Rc<Self>,
        tool_call: ToolCall,
        reason: String,
        reply: Message,
    ) -> Result<ApprovalDecision, ApprovalResolverError>;
}

pub(super) type SharedApprovalResolver<Http, Timer> = Rc<LlmApprovalResolver<Http, Timer>>;

enum ApprovalTarget {
    Tool(ToolCallId),
    Operation {
        key: Arc<()>,
        decision: async_channel::Sender<bool>,
    },
}

struct ApprovalRequest {
    agent: AgentId,
    request: InputRequestId,
    target: ApprovalTarget,
    tool_call: ToolCall,
    reason: String,
}

enum ApprovalState {
    Waiting(ApprovalRequest),
    Resolving {
        agent: AgentId,
        request: InputRequestId,
        tool_call_id: ToolCallId,
        future: ApprovalFuture,
    },
}

pub(super) struct ApprovalCompletion {
    agent: AgentId,
    request: InputRequestId,
    tool_call_id: ToolCallId,
    result: Result<ApprovalDecision, ApprovalResolverError>,
}

impl ApprovalCompletion {
    pub(super) fn into_parts(
        self,
    ) -> (
        AgentId,
        InputRequestId,
        ToolCallId,
        Result<ApprovalDecision, ApprovalResolverError>,
    ) {
        (self.agent, self.request, self.tool_call_id, self.result)
    }
}

pub(super) struct ApprovalDisplay {
    pub(super) request: InputRequestId,
    pub(super) kind: InputRequestKind,
}

pub(super) enum ApprovalRespondError {
    NotWaiting,
    Resolving,
    RequestMismatch { expected: InputRequestId },
}

pub(super) struct ApprovalFlow<Resolver> {
    resolver: Rc<Resolver>,
    next_request: u32,
    next_operation: Option<u32>,
    state: Option<ApprovalState>,
    queued: VecDeque<ApprovalRequest>,
}

impl<Resolver> ApprovalFlow<Resolver>
where
    Resolver: ApprovalResolver + 'static,
{
    pub(super) fn new(resolver: Rc<Resolver>) -> Self {
        Self {
            resolver,
            next_request: 1,
            next_operation: None,
            state: None,
            queued: VecDeque::new(),
        }
    }

    pub(super) fn request(
        &mut self,
        agent: AgentId,
        tool_call_id: ToolCallId,
        tool_call: ToolCall,
        reason: String,
    ) -> Option<ApprovalDisplay> {
        self.enqueue(agent, ApprovalTarget::Tool(tool_call_id), tool_call, reason)
    }

    pub(super) fn operation(
        &mut self,
        agent: AgentId,
        call: ToolCall,
        level: PermissionLevel,
        key: Arc<()>,
        decision: async_channel::Sender<bool>,
    ) -> Option<ApprovalDisplay> {
        if !can_request_operation(level, &call) {
            return None;
        }
        self.enqueue(
            agent,
            ApprovalTarget::Operation { key, decision },
            call,
            String::new(),
        )
    }

    // Return only the visible prompt. Queued requests and resolving tools have no UI to withdraw.
    pub(super) fn cancel_matching(
        &mut self,
        cancel: impl Fn(AgentId, Option<&Arc<()>>) -> bool,
    ) -> Option<InputRequestId> {
        let matches = |pending: &ApprovalRequest| {
            let key = match &pending.target {
                ApprovalTarget::Tool(_) => None,
                ApprovalTarget::Operation { key, .. } => Some(key),
            };
            cancel(pending.agent, key)
        };
        self.queued.retain(|pending| !matches(pending));
        let withdrawn = match self.state.as_ref()? {
            ApprovalState::Waiting(pending) if matches(pending) => Some(pending.request),
            ApprovalState::Resolving { agent, .. } if cancel(*agent, None) => None,
            _ => return None,
        };
        self.state = None;
        withdrawn
    }

    fn enqueue(
        &mut self,
        agent: AgentId,
        target: ApprovalTarget,
        tool_call: ToolCall,
        reason: String,
    ) -> Option<ApprovalDisplay> {
        // Delayed IM replies can outlive a session. Give operations a randomized
        // starting point in the upper half of the ID space, then advance in order.
        const OPERATION_BIT: u32 = 1 << 31;
        let request = match target {
            ApprovalTarget::Operation { .. } => {
                let id = self.next_operation.unwrap_or_else(|| {
                    RandomState::new().hash_one(&tool_call.id) as u32 | OPERATION_BIT
                });
                self.next_operation = Some(id.wrapping_add(1) | OPERATION_BIT);
                InputRequestId(id)
            }
            ApprovalTarget::Tool(_) => {
                let id = self.next_request;
                self.next_request = if id == OPERATION_BIT - 1 {
                    1
                } else {
                    id.wrapping_add(1)
                };
                InputRequestId(id)
            }
        };
        let pending = ApprovalRequest {
            agent,
            request,
            target,
            tool_call,
            reason,
        };
        if self.state.is_some() {
            self.queued.push_back(pending);
            None
        } else {
            let display = Self::display(&pending);
            self.state = Some(ApprovalState::Waiting(pending));
            Some(display)
        }
    }

    pub(super) fn respond(
        &mut self,
        level: PermissionLevel,
        received: InputRequestId,
        message: Message,
    ) -> Result<(), ApprovalRespondError> {
        let Some(state) = self.state.take() else {
            return Err(ApprovalRespondError::NotWaiting);
        };
        let request = match state {
            ApprovalState::Waiting(request) => request,
            resolving @ ApprovalState::Resolving { .. } => {
                self.state = Some(resolving);
                return Err(ApprovalRespondError::Resolving);
            }
        };
        if request.request != received {
            let expected = request.request;
            self.state = Some(ApprovalState::Waiting(request));
            return Err(ApprovalRespondError::RequestMismatch { expected });
        }

        let ApprovalRequest {
            agent,
            request,
            target,
            tool_call,
            reason,
        } = request;
        let tool_call_id = match target {
            ApprovalTarget::Tool(id) => id,
            ApprovalTarget::Operation { decision, .. } => {
                // Never infer consent for an irreversible operation from free text.
                let allow = can_request_operation(level, &tool_call)
                    && message.as_str().trim() == format!("allow {}", request.0);
                return decision
                    .try_send(allow)
                    .map_err(|_| ApprovalRespondError::NotWaiting);
            }
        };
        let future: ApprovalFuture = Box::pin(
            Rc::clone(&self.resolver)
                .resolve(tool_call, reason, message)
                .instrument(tracing::info_span!("approval.resolve")),
        );
        self.state = Some(ApprovalState::Resolving {
            agent,
            request,
            tool_call_id,
            future,
        });
        Ok(())
    }

    pub(super) fn poll(&mut self, context: &mut Context<'_>) -> Poll<Option<ApprovalCompletion>> {
        let Some(ApprovalState::Resolving { future, .. }) = self.state.as_mut() else {
            return Poll::Pending;
        };
        let Poll::Ready(result) = future.as_mut().poll(context) else {
            return Poll::Pending;
        };
        let state = self.state.take();
        let Some(ApprovalState::Resolving {
            agent,
            request,
            tool_call_id,
            ..
        }) = state
        else {
            self.state = state;
            return Poll::Pending;
        };
        Poll::Ready(Some(ApprovalCompletion {
            agent,
            request,
            tool_call_id,
            result,
        }))
    }

    pub(super) fn activate_next(&mut self) -> Option<ApprovalDisplay> {
        if self.state.is_some() {
            return None;
        }
        let pending = self.queued.pop_front()?;
        let display = Self::display(&pending);
        self.state = Some(ApprovalState::Waiting(pending));
        Some(display)
    }

    fn display(pending: &ApprovalRequest) -> ApprovalDisplay {
        ApprovalDisplay {
            request: pending.request,
            kind: match pending.target {
                ApprovalTarget::Tool(_) => InputRequestKind::PermissionApproval {
                    tool_call: pending.tool_call.clone(),
                    reason: pending.reason.clone(),
                },
                ApprovalTarget::Operation { .. } => InputRequestKind::OperationApproval {
                    tool_call: pending.tool_call.clone(),
                },
            },
        }
    }
}

#[derive(Debug, thiserror::Error)]
pub enum ApprovalResolverError {
    #[error("failed to initialize approval resolver LLM: {0}")]
    Init(#[from] InitError),
    #[error(transparent)]
    ToolSet(#[from] ToolSetError),
    #[error(transparent)]
    Chat(#[from] ChatError),
    #[error("approval resolver returned a malformed tool call")]
    MalformedToolCall,
}

#[cfg(test)]
#[allow(clippy::expect_used)]
mod tests {
    use super::*;

    struct ImmediateResolver;

    impl ApprovalResolver for ImmediateResolver {
        async fn resolve(
            self: Rc<Self>,
            _tool_call: ToolCall,
            _reason: String,
            _reply: Message,
        ) -> Result<ApprovalDecision, ApprovalResolverError> {
            Ok(ApprovalDecision::Approved)
        }
    }

    #[test]
    fn approvals_are_displayed_fifo_across_agents() {
        let mut flow = ApprovalFlow::new(Rc::new(ImmediateResolver));
        let first = flow
            .request(
                AgentId(1),
                ToolCallId::new(1),
                ToolCall::default(),
                "first".to_owned(),
            )
            .expect("first approval is displayed");
        assert_eq!(first.request, InputRequestId(1));
        assert!(flow
            .request(
                AgentId(2),
                ToolCallId::new(2),
                ToolCall::default(),
                "second".to_owned(),
            )
            .is_none());

        assert_eq!(
            flow.cancel_matching(|a, _| a == AgentId(1)),
            Some(first.request)
        );
        let second = flow
            .activate_next()
            .expect("cancelling the active approval displays the next one");
        assert_eq!(second.request, InputRequestId(2));
    }

    #[test]
    fn subtree_cancellation_removes_only_matching_queued_approvals() {
        let mut flow = ApprovalFlow::new(Rc::new(ImmediateResolver));
        let _ = flow.request(
            AgentId(1),
            ToolCallId::new(1),
            ToolCall::default(),
            "active".to_owned(),
        );
        let _ = flow.request(
            AgentId(2),
            ToolCallId::new(2),
            ToolCall::default(),
            "removed".to_owned(),
        );
        let _ = flow.request(
            AgentId(3),
            ToolCallId::new(3),
            ToolCall::default(),
            "survives".to_owned(),
        );

        assert!(flow.cancel_matching(|a, _| a == AgentId(2)).is_none());
        assert_eq!(
            flow.cancel_matching(|a, _| a == AgentId(1)),
            Some(InputRequestId(1))
        );
        let next = flow
            .activate_next()
            .expect("the unrelated queued approval remains");
        assert_eq!(next.request, InputRequestId(3));
    }
}
