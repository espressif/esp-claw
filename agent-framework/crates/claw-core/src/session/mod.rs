//! Session lifecycle, public stream/control API, and actor-owned state.

mod actor;
mod agent_slot;
mod approval;
mod control;
mod manager;
mod orchestration;
mod permission;
mod persistence;
mod state;
mod stream;

pub use approval::ApprovalResolverError;
pub use control::{
    InputMode, SessionControl, SessionControlError, SessionInputReceipt, SessionOperation,
};
pub use manager::{
    OpenSessionError, SessionCreateError, SessionDeleteError, SessionHistory, SessionHistoryError,
    SessionId, SessionPersistence,
};
pub(crate) use manager::{SessionManager, SessionManagerInitError};
pub use stream::{
    ContextProviderError, InputRequestId, InputRequestKind, IterationEvent, SessionCloseReason,
    SessionError, SessionEvent, SessionEventError, SessionInputError, SessionStream,
    SessionTurnError, ToolResultEvent, TurnEvent, TurnEventError, TurnId, TurnOrigin,
};
