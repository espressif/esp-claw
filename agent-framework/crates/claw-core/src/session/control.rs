use async_channel::{Receiver, Sender, TryRecvError};
use claw_permission::PermissionLevel;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::Arc;
use strum::IntoStaticStr;

use crate::agent::ReasoningEffort;

use super::{InputRequestId, SessionId};
use crate::Message;

/// Failure sending a command through a session control handle.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum SessionControlError {
    #[error("session is closed: {0}")]
    SessionClosed(SessionId),
    #[error("session is not waiting for input: {0}")]
    NotAwaitingInput(SessionId),
    #[error("session {session} is waiting for input request {expected}, not {received}")]
    InputRequestMismatch {
        session: SessionId,
        expected: InputRequestId,
        received: InputRequestId,
    },
    #[error("agent runtime is not running")]
    WorkerStopped,
    #[error("session input capacity is exhausted")]
    InputCapacity,
    #[error("session input was cancelled before acceptance")]
    InputCancelled,
}

const MAX_QUEUED_INPUTS: usize = 128;
const MAX_QUEUED_INPUT_BYTES: usize = 4 * 1024 * 1024;

// Shared by every control lease of one live actor. Permits remain attached to
// message data through mailbox admission and the actor's FIFO, not just its ack.
#[derive(Default)]
pub(super) struct InputBudget {
    count: AtomicUsize,
    bytes: AtomicUsize,
}
pub(super) struct InputPermit {
    budget: Arc<InputBudget>,
    bytes: usize,
}
impl Drop for InputPermit {
    fn drop(&mut self) {
        self.budget.count.fetch_sub(1, Ordering::AcqRel);
        self.budget.bytes.fetch_sub(self.bytes, Ordering::AcqRel);
    }
}
pub(super) struct QueuedInput {
    pub(super) message: Message,
    pub(super) permit: InputPermit,
}
impl InputBudget {
    fn reserve(self: &Arc<Self>, bytes: usize) -> Result<InputPermit, SessionControlError> {
        self.count
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |count| {
                (count < MAX_QUEUED_INPUTS).then(|| count.saturating_add(1))
            })
            .map_err(|_| SessionControlError::InputCapacity)?;
        if self
            .bytes
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |used| {
                used.checked_add(bytes)
                    .filter(|next| *next <= MAX_QUEUED_INPUT_BYTES)
            })
            .is_err()
        {
            self.count.fetch_sub(1, Ordering::AcqRel);
            return Err(SessionControlError::InputCapacity);
        }
        Ok(InputPermit {
            budget: Arc::clone(self),
            bytes,
        })
    }
}

/// Nonblocking observation of an input command's actor acceptance.
/// Dropping a receipt does not retract an accepted input; call cancel before
/// acceptance to request cancellation, then retain the receipt until terminal.
pub struct SessionInputReceipt {
    result: Receiver<Result<(), SessionControlError>>,
    cancelled: Arc<AtomicBool>,
}
impl SessionInputReceipt {
    pub fn try_result(&self) -> Option<Result<(), SessionControlError>> {
        match self.result.try_recv() {
            Ok(result) => Some(result),
            Err(TryRecvError::Empty) => None,
            Err(TryRecvError::Closed) => Some(Err(SessionControlError::WorkerStopped)),
        }
    }

    pub fn cancel(&self) {
        self.cancelled.store(true, Ordering::Release);
    }
}

#[derive(Clone, Copy, Debug, IntoStaticStr, PartialEq, Eq)]
pub(super) enum ControlOp {
    #[strum(serialize = "interrupt")]
    Interrupt,
    #[strum(serialize = "cancel")]
    Cancel,
}

/// One decision for an operation inside a running tool. Dropping it withdraws the prompt.
pub struct SessionOperation {
    commands: Sender<SessionCommand>,
    key: Arc<()>,
    result: Receiver<bool>,
}

impl SessionOperation {
    /// None while waiting. A closed session or cancelled turn denies the operation.
    pub fn try_result(&self) -> Option<bool> {
        match self.result.try_recv() {
            Ok(decision) => Some(decision),
            Err(TryRecvError::Empty) => None,
            Err(TryRecvError::Closed) => Some(false),
        }
    }
}

impl Drop for SessionOperation {
    fn drop(&mut self) {
        // The actor mailbox is unbounded. A closed actor already dropped its prompts.
        let _ = self
            .commands
            .try_send(SessionCommand::WithdrawOperation(Arc::clone(&self.key)));
    }
}

/// Dispatch mode for a session input message.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InputMode {
    /// Queue behind any active turn without interrupting it.
    Append,
    /// Interrupt the active turn, then queue the message.
    Interrupt,
    /// Answer a pending input request inside the active turn.
    Respond(InputRequestId),
}

pub(super) enum SessionCommand {
    Operation {
        lease: u64,
        agent: crate::AgentId,
        turn: super::TurnId,
        call: crate::ToolCall,
        key: Arc<()>,
        decision: Sender<bool>,
    },
    WithdrawOperation(Arc<()>),
    Input {
        lease: u64,
        mode: InputMode,
        message: QueuedInput,
        cancelled: Arc<AtomicBool>,
        ack: Sender<Result<(), SessionControlError>>,
    },
    Control {
        lease: u64,
        op: ControlOp,
        ack: Sender<Result<(), SessionControlError>>,
    },
    SetReasoningEffort {
        lease: u64,
        effort: ReasoningEffort,
        ack: Sender<Result<(), SessionControlError>>,
    },
    SetPermissionLevel {
        lease: u64,
        level: PermissionLevel,
        ack: Sender<Result<(), SessionControlError>>,
    },
    Close {
        lease: u64,
        ack: Sender<Result<(), SessionControlError>>,
    },
}

/// Cloneable write/control half of an open session.
#[derive(Clone)]
pub struct SessionControl {
    lease: u64,
    commands: Sender<SessionCommand>,
    input_budget: Arc<InputBudget>,
}

impl SessionControl {
    pub(super) fn new(
        lease: u64,
        commands: Sender<SessionCommand>,
        input_budget: Arc<InputBudget>,
    ) -> Self {
        Self {
            lease,
            commands,
            input_budget,
        }
    }

    /// Ask for one concrete operation in a live tool, using its trusted execution identity.
    pub fn request_operation(
        &self,
        agent: crate::AgentId,
        turn: super::TurnId,
        call: crate::ToolCall,
    ) -> Result<SessionOperation, SessionControlError> {
        let (decision, result) = async_channel::bounded(1);
        let key = Arc::new(());
        self.commands
            .try_send(SessionCommand::Operation {
                lease: self.lease,
                agent,
                turn,
                call,
                key: Arc::clone(&key),
                decision,
            })
            .map_err(|_| SessionControlError::WorkerStopped)?;
        Ok(SessionOperation {
            commands: self.commands.clone(),
            key,
            result,
        })
    }

    fn queue_input(&self, message: Message) -> Result<QueuedInput, SessionControlError> {
        let permit = self.input_budget.reserve(message.as_str().len())?;
        Ok(QueuedInput { message, permit })
    }

    /// Submit without waiting using the specified dispatch mode. The receipt
    /// reports actor acceptance, not turn completion. All input APIs share the
    /// actor's quota.
    pub fn try_input(
        &self,
        message: Message,
        mode: InputMode,
    ) -> Result<SessionInputReceipt, SessionControlError> {
        let message = self.queue_input(message)?;
        let (ack, result) = async_channel::bounded(1);
        let cancelled = Arc::new(AtomicBool::new(false));
        self.commands
            .try_send(SessionCommand::Input {
                lease: self.lease,
                mode,
                message,
                cancelled: Arc::clone(&cancelled),
                ack,
            })
            .map_err(|_| SessionControlError::WorkerStopped)?;
        Ok(SessionInputReceipt { result, cancelled })
    }

    async fn send_input(
        &self,
        message: Message,
        mode: InputMode,
    ) -> Result<(), SessionControlError> {
        let message = self.queue_input(message)?;
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send(SessionCommand::Input {
                lease: self.lease,
                mode,
                message,
                cancelled: Arc::new(AtomicBool::new(false)),
                ack,
            })
            .await
            .map_err(|_| SessionControlError::WorkerStopped)?;
        result
            .recv()
            .await
            .unwrap_or(Err(SessionControlError::WorkerStopped))
    }

    /// Append one message to this session's FIFO inbox.
    ///
    /// This resolves when the actor queues the message, not when its turn ends.
    pub async fn append(&self, message: Message) -> Result<(), SessionControlError> {
        self.send_input(message, InputMode::Append).await
    }

    /// Respond to one input request inside the current turn.
    ///
    /// This resolves when the actor accepts the response, not when the turn
    /// resumes or ends. The request id prevents a delayed response from being
    /// applied to a newer request.
    pub async fn respond(
        &self,
        request: InputRequestId,
        message: Message,
    ) -> Result<(), SessionControlError> {
        self.send_input(message, InputMode::Respond(request)).await
    }

    /// Apply a new reasoning effort at the next Agent iteration boundary.
    pub async fn set_reasoning_effort(
        &self,
        effort: ReasoningEffort,
    ) -> Result<(), SessionControlError> {
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send(SessionCommand::SetReasoningEffort {
                lease: self.lease,
                effort,
                ack,
            })
            .await
            .map_err(|_| SessionControlError::WorkerStopped)?;
        result
            .recv()
            .await
            .unwrap_or(Err(SessionControlError::WorkerStopped))
    }

    /// Apply a new permission level to subsequent action authorizations.
    pub async fn set_permission_level(
        &self,
        level: PermissionLevel,
    ) -> Result<(), SessionControlError> {
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send(SessionCommand::SetPermissionLevel {
                lease: self.lease,
                level,
                ack,
            })
            .await
            .map_err(|_| SessionControlError::WorkerStopped)?;
        result
            .recv()
            .await
            .unwrap_or(Err(SessionControlError::WorkerStopped))
    }

    /// Request a stop at the current Agent turn's iteration boundary.
    pub async fn interrupt(&self) -> Result<(), SessionControlError> {
        self.send_control(ControlOp::Interrupt).await
    }

    /// Cooperatively abort the current Agent turn immediately.
    pub async fn cancel(&self) -> Result<(), SessionControlError> {
        self.send_control(ControlOp::Cancel).await
    }

    /// Close this event stream. The session id stays live; dirty state is
    /// persisted by the runtime's global persistence boundary.
    pub async fn close(&self) -> Result<(), SessionControlError> {
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send(SessionCommand::Close {
                lease: self.lease,
                ack,
            })
            .await
            .map_err(|_| SessionControlError::WorkerStopped)?;
        result
            .recv()
            .await
            .unwrap_or(Err(SessionControlError::WorkerStopped))
    }

    async fn send_control(&self, op: ControlOp) -> Result<(), SessionControlError> {
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send(SessionCommand::Control {
                lease: self.lease,
                op,
                ack,
            })
            .await
            .map_err(|_| SessionControlError::WorkerStopped)?;
        result
            .recv()
            .await
            .unwrap_or(Err(SessionControlError::WorkerStopped))
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn all_input_apis_share_capacity_until_messages_are_released() {
        let (sender, commands) = async_channel::unbounded();
        let budget = Arc::new(InputBudget::default());
        let control = SessionControl::new(1, sender, Arc::clone(&budget));
        let clone = control.clone();
        for _ in 0..MAX_QUEUED_INPUTS {
            control
                .try_input(Message::text("x"), InputMode::Interrupt)
                .unwrap();
        }
        assert!(matches!(
            clone.try_input(Message::text("x"), InputMode::Interrupt),
            Err(SessionControlError::InputCapacity)
        ));
        assert!(matches!(
            clone.try_input(Message::text("x"), InputMode::Append),
            Err(SessionControlError::InputCapacity)
        ));
        assert_eq!(
            futures_lite::future::block_on(clone.append(Message::text("legacy"))),
            Err(SessionControlError::InputCapacity)
        );
        assert_eq!(
            futures_lite::future::block_on(
                clone.respond(InputRequestId::new(1), Message::text("legacy"))
            ),
            Err(SessionControlError::InputCapacity)
        );
        drop(commands.try_recv().unwrap());
        clone
            .try_input(Message::text("released"), InputMode::Append)
            .unwrap();
        drop(commands);
        drop(clone);
        drop(control);
        assert_eq!(budget.count.load(Ordering::Acquire), 0);
        assert_eq!(budget.bytes.load(Ordering::Acquire), 0);
    }

    #[test]
    fn byte_rejection_rolls_back_and_receipt_retains_cancellation() {
        let budget = Arc::new(InputBudget::default());
        let permit = budget.reserve(MAX_QUEUED_INPUT_BYTES).unwrap();
        assert!(matches!(
            budget.reserve(1),
            Err(SessionControlError::InputCapacity)
        ));
        assert_eq!(budget.count.load(Ordering::Acquire), 1);
        drop(permit);
        let (sender, commands) = async_channel::unbounded();
        let control = SessionControl::new(1, sender, Arc::clone(&budget));
        let receipt = control
            .try_input(Message::text("cancel"), InputMode::Append)
            .unwrap();
        assert_eq!(receipt.try_result(), None);
        receipt.cancel();
        if let SessionCommand::Input {
            mode,
            cancelled,
            ack,
            ..
        } = commands.try_recv().unwrap()
        {
            assert_eq!(mode, InputMode::Append);
            assert!(cancelled.load(Ordering::Acquire));
            ack.try_send(Err(SessionControlError::InputCancelled))
                .unwrap();
        }
        assert_eq!(
            receipt.try_result(),
            Some(Err(SessionControlError::InputCancelled))
        );
        assert_eq!(budget.count.load(Ordering::Acquire), 0);
        drop(commands);
        assert!(matches!(
            control.try_input(Message::text("closed"), InputMode::Interrupt),
            Err(SessionControlError::WorkerStopped)
        ));
        assert_eq!(budget.bytes.load(Ordering::Acquire), 0);
    }
}
