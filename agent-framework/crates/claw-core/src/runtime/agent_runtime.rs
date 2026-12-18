//! Process runtime ownership and configuration entry point.

use std::io;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};

use async_channel::Sender;
use claw_api::{ClawApiConfig, InitError};
use claw_interface::http::StreamingHttp;
use claw_interface::{
    ClawExecutor, ClawFs, ClawHttp, ClawThread, ClawTimer, CoreAffinity, Priority, WorkerHandle,
};
use claw_memory::LongTermInitError;
use claw_persistence::{PersistenceError, SharedPersistence};
use claw_skill::SkillError;
use claw_tool::ToolRegistry;

use crate::agent::AgentManagerError;
use crate::config::{ApiPurpose, SharedApiManager};
use crate::session::{
    OpenSessionError, SessionControl, SessionCreateError, SessionDeleteError, SessionHistory,
    SessionHistoryError, SessionId, SessionPersistence, SessionStream,
};
use crate::SYSTEM_TRACE_SCOPE;

use super::worker::{run_runtime_worker, RuntimeCommand};

pub(super) const RUNTIME_TRACE_TASK: &str = "agent-runtime";
const RUNTIME_WORKER_STACK_SIZE: usize = 64 * 1024;

// Use Mutex+Condvar instead of std::sync::mpsc because std::sync::mpmc uses align(64) CachePadded,
// triggering an LLVM Xtensa prologue stack-realignment bug on device.
pub(super) struct InitResultSender<T> {
    slot: Arc<(Mutex<Option<Option<T>>>, Condvar)>,
    sent: bool,
}

pub(super) struct InitResultReceiver<T> {
    slot: Arc<(Mutex<Option<Option<T>>>, Condvar)>,
}

fn init_result_channel<T>() -> (InitResultSender<T>, InitResultReceiver<T>) {
    let slot = Arc::new((Mutex::new(None), Condvar::new()));
    (
        InitResultSender {
            slot: Arc::clone(&slot),
            sent: false,
        },
        InitResultReceiver { slot },
    )
}

impl<T> InitResultSender<T> {
    pub(super) fn send(mut self, value: T) {
        let mut guard = self.slot.0.lock().unwrap_or_else(|e| e.into_inner());
        *guard = Some(Some(value));
        self.sent = true;
        self.slot.1.notify_one();
    }
}

impl<T> Drop for InitResultSender<T> {
    fn drop(&mut self) {
        if !self.sent {
            let mut guard = self.slot.0.lock().unwrap_or_else(|e| e.into_inner());
            if guard.is_none() {
                *guard = Some(None);
                self.slot.1.notify_one();
            }
        }
    }
}

impl<T> InitResultReceiver<T> {
    fn recv(self) -> Option<T> {
        let mut guard = self.slot.0.lock().unwrap_or_else(|e| e.into_inner());
        while guard.is_none() {
            guard = self.slot.1.wait(guard).unwrap_or_else(|e| e.into_inner());
        }
        guard.take().flatten()
    }
}

/// What can go wrong while building an [`AgentRuntime`].
#[derive(Debug, thiserror::Error)]
pub enum AgentRuntimeBuildError {
    #[error("persistence directory is required")]
    MissingPersistenceDir,
    #[error("failed to load long-term memory: {0}")]
    LongTermInit(#[from] LongTermInitError),
    #[error("failed to load skill catalog: {0}")]
    SkillRegistry(#[from] SkillError),
    #[error("failed to initialize persistence: {0}")]
    Persistence(#[from] PersistenceError),
    #[error("invalid persisted session id: {0}")]
    InvalidSessionId(#[from] claw_utils::IdParseError),
    #[error("persisted session state is missing: {0}")]
    MissingPersistedSessionState(SessionId),
    #[error("failed to reconcile persisted agents: {0}")]
    AgentReconciliation(String),
    #[error("failed to spawn the agent runtime worker: {0}")]
    WorkerSpawn(#[from] io::Error),
    #[error("agent runtime worker exited before signalling readiness")]
    WorkerExitedBeforeReady,
}

impl From<AgentManagerError> for AgentRuntimeBuildError {
    fn from(error: AgentManagerError) -> Self {
        match error {
            AgentManagerError::MissingPersistenceDir => Self::MissingPersistenceDir,
            AgentManagerError::LongTermInit(source) => Self::LongTermInit(source),
            AgentManagerError::SkillRegistry(source) => Self::SkillRegistry(source),
            AgentManagerError::AgentReconciliation(source) => {
                Self::AgentReconciliation(source.to_string())
            }
        }
    }
}

/// The process-level execution runtime.
///
/// Cloning is intentionally not provided: the handle owns the worker's lifetime
/// and joins it on drop. Wrap it in an `Arc` to share.
pub struct AgentRuntime {
    skill_registry: Arc<dyn claw_skill::SkillRegistry>,
    commands: Sender<RuntimeCommand>,
    worker: Mutex<Option<WorkerHandle>>,
    /// Shared with the worker: turns read the per-purpose config from it at
    /// each iteration; this handle side updates it via [`link_api`](Self::link_api).
    api_manager: SharedApiManager,
    active_subagents: Arc<AtomicUsize>,
}

impl AgentRuntime {
    /// The same catalog and package service used by every agent in this runtime.
    pub fn skill_registry(&self) -> Arc<dyn claw_skill::SkillRegistry> {
        Arc::clone(&self.skill_registry)
    }

    /// Return the number of currently active (non-idle, non-approval-blocked) child subagents.
    pub fn active_subagents(&self) -> usize {
        self.active_subagents.load(Ordering::Acquire)
    }

    /// Start the runtime worker and restore persistent runtime metadata.
    ///
    /// # Errors
    ///
    /// Returns [`AgentRuntimeBuildError`] when persistent state cannot be
    /// restored or the worker cannot be started.
    pub fn new<Filesystem, Http, Timer, Thread, Executor>(
        filesystem: Arc<Filesystem>,
        tool_registry: Arc<ToolRegistry>,
        persistence: SharedPersistence<Filesystem>,
        persistence_dir: String,
        skill_roots: Vec<String>,
        writable_skill_root: Option<String>,
    ) -> Result<Self, AgentRuntimeBuildError>
    where
        Filesystem: ClawFs + 'static,
        Http: ClawHttp + StreamingHttp + Default + 'static,
        Timer: ClawTimer + Default + 'static,
        Thread: ClawThread,
        Executor: ClawExecutor + 'static,
    {
        let (commands, command_rx) = async_channel::unbounded();
        let (init_result_tx, ready_rx) = init_result_channel();

        let api_manager = SharedApiManager::default();
        let worker_api_manager = Arc::clone(&api_manager);
        let active_subagents = Arc::new(AtomicUsize::new(0));
        let worker_active_subagents = Arc::clone(&active_subagents);

        let worker = Thread::spawn_worker(
            "claw_agent_runtime",
            RUNTIME_WORKER_STACK_SIZE,
            Priority::Normal,
            CoreAffinity::Any,
            move || {
                run_runtime_worker::<Filesystem, Http, Timer, Executor>(
                    filesystem,
                    tool_registry,
                    persistence,
                    persistence_dir,
                    skill_roots,
                    writable_skill_root,
                    command_rx,
                    init_result_tx,
                    worker_api_manager,
                    worker_active_subagents,
                );
            },
        )?;

        match ready_rx.recv() {
            Some(Ok(skill_registry)) => Ok(Self {
                skill_registry,
                commands,
                worker: Mutex::new(Some(worker)),
                api_manager,
                active_subagents,
            }),
            Some(Err(error)) => {
                worker.join();
                Err(error)
            }
            None => {
                worker.join();
                Err(AgentRuntimeBuildError::WorkerExitedBeforeReady)
            }
        }
    }

    /// Register an LLM API config for a purpose.
    ///
    /// Takes `&self`: the manager is behind an `RwLock`, and updates are picked up
    /// at the start of the next Agent iteration, so this never interrupts an
    /// in-flight LLM/tool operation.
    ///
    /// # Errors
    ///
    /// Returns [`InitError`] without changing bindings when `api` is invalid.
    pub fn link_api(
        &self,
        api: ClawApiConfig,
        purpose: ApiPurpose,
        default: bool,
    ) -> Result<(), InitError> {
        self.api_manager
            .write()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
            .link_api(api, purpose, default)
    }

    /// Open a Session's long-lived event stream.
    ///
    /// # Errors
    ///
    /// Returns [`OpenSessionError`] when the Session cannot be opened.
    pub fn open_session(
        &self,
        session: SessionId,
    ) -> Result<(SessionControl, SessionStream), OpenSessionError> {
        let span = tracing::info_span!(
            "session",
            run.system = SYSTEM_TRACE_SCOPE,
            run.session = %session,
        );
        let _enter = span.enter();
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .try_send(RuntimeCommand::OpenSession { session, ack })
            .map_err(|_| {
                log::error!("session {session} open rejected: runtime stopped");
                tracing::error!(name: "open_rejected", reason = "runtime_stopped");
                OpenSessionError::WorkerStopped
            })?;
        match result.recv_blocking() {
            Ok(Ok(connection)) => {
                log::info!("session {session} opened");
                tracing::info!(name: "opened", "");
                Ok(connection)
            }
            Ok(Err(error)) => {
                match &error {
                    OpenSessionError::SessionNotFound(_) => {
                        log::warn!("session {session} open rejected: session not found");
                        tracing::warn!(name: "open_rejected", reason = "session_not_found");
                    }
                    OpenSessionError::AlreadyOpen(_) => {
                        log::warn!("session {session} open rejected: already open");
                        tracing::warn!(name: "open_rejected", reason = "already_open");
                    }
                    OpenSessionError::WorkerStopped => {
                        log::error!("session {session} open rejected: runtime stopped");
                        tracing::error!(name: "open_rejected", reason = "runtime_stopped");
                    }
                }
                Err(error)
            }
            Err(_) => {
                log::error!("session {session} open rejected: runtime stopped");
                tracing::error!(name: "open_rejected", reason = "runtime_stopped");
                Err(OpenSessionError::WorkerStopped)
            }
        }
    }

    /// Create a fresh isolated Session.
    ///
    /// # Errors
    ///
    /// Returns [`SessionCreateError`] when the Session cannot be created.
    pub fn create_session(
        &self,
        persistence: SessionPersistence,
    ) -> Result<SessionId, SessionCreateError> {
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send_blocking(RuntimeCommand::CreateSession { persistence, ack })
            .map_err(|_| SessionCreateError::WorkerStopped)?;
        let session = result
            .recv_blocking()
            .unwrap_or(Err(SessionCreateError::WorkerStopped))?;
        let span = tracing::info_span!(
            "session.create",
            run.system = SYSTEM_TRACE_SCOPE,
            run.session = %session,
        );
        let _enter = span.enter();
        log::info!("session {session} created: persistence={persistence:?}");
        tracing::info!(name: "created", persistence = ?persistence);
        Ok(session)
    }

    /// Return live Sessions, sorted by id.
    pub fn list_sessions(&self) -> Vec<SessionId> {
        let (ack, result) = async_channel::bounded(1);
        if self
            .commands
            .send_blocking(RuntimeCommand::ListSessions { ack })
            .is_err()
        {
            return Vec::new();
        }
        result.recv_blocking().unwrap_or_default()
    }

    /// Read committed messages without opening or consuming the session stream.
    pub fn session_history(
        &self,
        session: SessionId,
    ) -> Result<SessionHistory, SessionHistoryError> {
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .send_blocking(RuntimeCommand::ReadHistory { session, ack })
            .map_err(|_| SessionHistoryError::WorkerStopped)?;
        result
            .recv_blocking()
            .map_err(|_| SessionHistoryError::WorkerStopped)?
    }

    /// Delete a live Session and its associated runtime state.
    ///
    /// # Errors
    ///
    /// Returns [`SessionDeleteError`] when the complete deletion transaction fails.
    pub fn delete_session(&self, session: SessionId) -> Result<(), SessionDeleteError> {
        let span = tracing::info_span!(
            "session.delete",
            run.system = SYSTEM_TRACE_SCOPE,
            run.session = %session,
        );
        let _enter = span.enter();
        let (ack, result) = async_channel::bounded(1);
        self.commands
            .try_send(RuntimeCommand::DeleteSession { session, ack })
            .map_err(|_| {
                log::error!("session {session} delete rejected: runtime stopped");
                tracing::error!(name: "delete_rejected", reason = "runtime_stopped");
                SessionDeleteError::WorkerStopped
            })?;
        match result.recv_blocking() {
            Ok(Ok(())) => Ok(()),
            Ok(Err(error)) => {
                match &error {
                    SessionDeleteError::SessionNotFound(_) => {
                        log::warn!("session {session} delete rejected: session not found");
                        tracing::warn!(name: "delete_rejected", reason = "session_not_found");
                    }
                    SessionDeleteError::AlreadyDeleting(_) => {
                        log::warn!("session {session} delete rejected: already deleting");
                        tracing::warn!(name: "delete_rejected", reason = "already_deleting");
                    }
                    SessionDeleteError::WorkerStopped => {
                        log::error!("session {session} delete rejected: runtime stopped");
                        tracing::error!(name: "delete_rejected", reason = "runtime_stopped");
                    }
                    SessionDeleteError::Agent(_) => {
                        log::error!("session {session} delete rejected: agent cleanup failed");
                        tracing::error!(name: "delete_rejected", reason = "agent");
                    }
                    SessionDeleteError::Persistence(_) => {
                        log::error!("session {session} delete rejected: persistence failed");
                        tracing::error!(name: "delete_rejected", reason = "persistence");
                    }
                    SessionDeleteError::InvalidInstanceId(_) => {
                        log::error!("session {session} delete rejected: invalid instance id");
                        tracing::error!(name: "delete_rejected", reason = "invalid_instance_id");
                    }
                }
                Err(error)
            }
            Err(_) => {
                log::error!("session {session} delete rejected: runtime stopped");
                tracing::error!(name: "delete_rejected", reason = "runtime_stopped");
                Err(SessionDeleteError::WorkerStopped)
            }
        }
    }
}

impl Drop for AgentRuntime {
    fn drop(&mut self) {
        let span = tracing::info_span!(
            "agent.runtime.shutdown",
            trace.task = RUNTIME_TRACE_TASK,
            run.system = SYSTEM_TRACE_SCOPE,
        );
        let _enter = span.enter();
        let _ = self.commands.try_send(RuntimeCommand::Stop);
        if let Some(worker) = self
            .worker
            .lock()
            .unwrap_or_else(|poison| poison.into_inner())
            .take()
        {
            worker.join();
        }
    }
}
