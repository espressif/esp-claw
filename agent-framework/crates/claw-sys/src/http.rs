//! `ClawHttp`/`StreamingHttp` drivers over `esp_http_client`, porting
//! `claw_llm_http_transport.c`.
//!
//! The pure-Rust helpers (auth header construction, error-body parsing) are
//! host-testable; only the `esp_http_client` plumbing is gated to the espidf
//! target.

use claw_interface::http::HttpStatusCode;
use serde_json::{json, Value};

/// Rewrite an LLM streaming request into a regular JSON request. This helper
/// is used only by the ESP-IDF transport; host transports keep real SSE.
#[cfg_attr(not(target_os = "espidf"), allow(dead_code))]
fn non_streaming_request_body(body: &str) -> Option<String> {
    let mut root = serde_json::from_str::<Value>(body).ok()?;
    let object = root.as_object_mut()?;
    object.insert("stream".to_string(), Value::Bool(false));
    object.remove("stream_options");
    serde_json::to_string(&root).ok()
}

fn push_sse_data(out: &mut String, value: &Value) -> Option<()> {
    out.push_str("data: ");
    out.push_str(&serde_json::to_string(value).ok()?);
    out.push_str("\n\n");
    Some(())
}

/// Convert one complete OpenAI-compatible response into a single local SSE
/// delta followed by `[DONE]`. No SSE bytes cross the network.
fn openai_response_to_local_sse(mut root: Value) -> Option<String> {
    let choice = root
        .get_mut("choices")?
        .as_array_mut()?
        .first_mut()?
        .as_object_mut()?;
    let message = choice.remove("message")?;
    choice.insert("delta".to_string(), message);

    let mut out = String::new();
    push_sse_data(&mut out, &root)?;
    out.push_str("data: [DONE]\n\n");
    Some(out)
}

/// Convert one complete Anthropic Messages response into local content-block
/// events understood by the existing parser. No SSE bytes cross the network.
fn anthropic_response_to_local_sse(root: &Value) -> Option<String> {
    let content = root.get("content")?.as_array()?;
    let mut out = String::new();

    if let Some(usage) = root.get("usage") {
        push_sse_data(
            &mut out,
            &json!({ "type": "message_start", "message": { "usage": usage } }),
        )?;
    }

    for (index, block) in content.iter().enumerate() {
        match block.get("type").and_then(Value::as_str) {
            Some("thinking") => {
                push_sse_data(
                    &mut out,
                    &json!({
                        "type": "content_block_start",
                        "index": index,
                        "content_block": { "type": "thinking" },
                    }),
                )?;
                push_sse_data(
                    &mut out,
                    &json!({
                        "type": "content_block_delta",
                        "index": index,
                        "delta": {
                            "type": "thinking_delta",
                            "thinking": block.get("thinking").and_then(Value::as_str).unwrap_or_default(),
                        },
                    }),
                )?;
            }
            Some("text") => {
                push_sse_data(
                    &mut out,
                    &json!({
                        "type": "content_block_start",
                        "index": index,
                        "content_block": { "type": "text", "text": "" },
                    }),
                )?;
                push_sse_data(
                    &mut out,
                    &json!({
                        "type": "content_block_delta",
                        "index": index,
                        "delta": {
                            "type": "text_delta",
                            "text": block.get("text").and_then(Value::as_str).unwrap_or_default(),
                        },
                    }),
                )?;
            }
            Some("tool_use") => {
                push_sse_data(
                    &mut out,
                    &json!({
                        "type": "content_block_start",
                        "index": index,
                        "content_block": {
                            "type": "tool_use",
                            "id": block.get("id").and_then(Value::as_str).unwrap_or_default(),
                            "name": block.get("name").and_then(Value::as_str).unwrap_or_default(),
                        },
                    }),
                )?;
                let arguments = match block.get("input") {
                    Some(input) => serde_json::to_string(input).ok()?,
                    None => "{}".to_string(),
                };
                push_sse_data(
                    &mut out,
                    &json!({
                        "type": "content_block_delta",
                        "index": index,
                        "delta": { "type": "input_json_delta", "partial_json": arguments },
                    }),
                )?;
            }
            _ => continue,
        }
        push_sse_data(
            &mut out,
            &json!({ "type": "content_block_stop", "index": index }),
        )?;
    }

    let mut stop = json!({ "type": "message_stop" });
    if let Some(usage) = root.get("usage") {
        stop["usage"] = usage.clone();
    }
    push_sse_data(&mut out, &stop)?;
    Some(out)
}

/// Adapt one complete non-streaming provider response to the existing local
/// parser contract. Unknown or malformed shapes are passed through as one data
/// frame so the upper parser reports its normal typed parse/empty error.
#[cfg_attr(not(target_os = "espidf"), allow(dead_code))]
fn response_to_local_sse(body: &str) -> Vec<u8> {
    let parsed = serde_json::from_str::<Value>(body).ok();
    let converted = parsed.as_ref().and_then(|root| {
        if root.get("choices").is_some() {
            openai_response_to_local_sse(root.clone())
        } else if root.get("content").is_some() {
            anthropic_response_to_local_sse(root)
        } else {
            None
        }
    });
    converted
        .unwrap_or_else(|| format!("data: {body}\n\ndata: [DONE]\n\n"))
        .into_bytes()
}

/// Build the error message for a non-200 response, mirroring
/// `parse_error_message_body`: prefer `error.message`, then top-level
/// `message`, else a truncated body echo.
#[cfg_attr(not(target_os = "espidf"), allow(dead_code))]
fn parse_error_message_body(body: &str, status: HttpStatusCode) -> String {
    if body.is_empty() {
        return format!("HTTP {status}");
    }
    match serde_json::from_str::<serde_json::Value>(body)
        .ok()
        .and_then(|root| extract_message(&root))
    {
        Some(msg) => format!("HTTP {status}: {msg}"),
        None => format!("HTTP {status}: {}", truncate(body, 160)),
    }
}

/// First non-empty string among `error.message` then top-level `message`.
#[cfg_attr(not(target_os = "espidf"), allow(dead_code))]
fn extract_message(root: &serde_json::Value) -> Option<String> {
    let nested = root.get("error").and_then(|e| e.get("message"));
    [nested, root.get("message")]
        .into_iter()
        .flatten()
        .filter_map(serde_json::Value::as_str)
        .find(|s| !s.is_empty())
        .map(str::to_owned)
}

#[cfg_attr(not(target_os = "espidf"), allow(dead_code))]
fn truncate(s: &str, max: usize) -> &str {
    if s.len() <= max {
        return s;
    }
    let mut end = max;
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

#[cfg(target_os = "espidf")]
pub use espidf_driver::{EspHttpByteStream, EspIdfHttp};

#[cfg(target_os = "espidf")]
mod espidf_driver {
    use super::{non_streaming_request_body, parse_error_message_body, response_to_local_sse};
    use claw_interface::http::{
        blocking, Cancel, ClawHttp, HttpError, HttpGetRequest, HttpJsonRequest, HttpRequestFailure,
        HttpResponse, HttpResponseFuture, HttpStatusCode, StreamingHttp,
    };
    use core::ffi::{c_char, c_int, c_void};
    use core::future::Future;
    use core::marker::PhantomData;
    use core::pin::Pin;
    use core::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
    use core::task::{Context, Poll};
    use futures_lite::Stream;
    use std::ffi::CString;
    use std::time::{Duration, Instant};

    const DEFAULT_INITIAL_URL: &str = "http://127.0.0.1/";

    // `esp_err_t` sentinels from components/esp_common/include/esp_err.h.
    const ESP_OK: c_int = 0;
    const ESP_FAIL: c_int = -1;
    const ESP_ERR_HTTP_WRITE_DATA: c_int = 0x7003;
    /// ESP-IDF's async HTTP sentinel when an operation is still in progress
    /// (`ESP_ERR_HTTP_BASE + 7`, see `esp_http_client.h`).
    const ESP_ERR_HTTP_EAGAIN: c_int = 0x7007;
    const ERRNO_NONE: c_int = 0;
    const ERRNO_EAGAIN: c_int = 11;
    const ERRNO_EINPROGRESS: c_int = 119;
    const ESP_LOG_ERROR: c_int = 1;

    /// Give FreeRTOS's idle and system tasks a real scheduling window after a
    /// native async step reports that it would block.
    const HTTP_RETRY_DELAY_MS: u64 = 1;
    /// Bound simultaneous LLM HTTP requests on the embedded target. Responses
    /// are ordinary buffered JSON; waiting remains cooperative.
    const REQUEST_LIMIT: usize = 2;
    static ACTIVE_REQUESTS: AtomicUsize = AtomicUsize::new(0);
    static NEXT_CLIENT_ID: AtomicUsize = AtomicUsize::new(1);
    static HTTP_POLL_LOGS_FILTERED: AtomicBool = AtomicBool::new(false);

    // --- esp_http_client FFI ------------------------------------------------
    #[repr(C)]
    struct esp_http_client_event_t {
        event_id: c_int,
        client: *mut c_void,
        data: *mut c_void,
        data_len: c_int,
        user_data: *mut c_void,
        header_key: *mut c_char,
        header_value: *mut c_char,
    }

    // ESP-IDF v6.1's esp_http_client_event_id_t inserts
    // ON_HEADERS_COMPLETE and ON_STATUS_CODE between ON_HEADER and ON_DATA.
    // `claw_rs_idf_compat.c` asserts every value consumed here so an SDK enum
    // change fails the firmware build instead of silently dropping body data.
    const HTTP_EVENT_HEADERS_SENT: c_int = 2;
    const HTTP_EVENT_ON_HEADER: c_int = 3;
    const HTTP_EVENT_ON_STATUS_CODE: c_int = 5;
    const HTTP_EVENT_ON_DATA: c_int = 6;
    const HTTP_EVENT_ON_FINISH: c_int = 7;
    const HTTP_METHOD_GET: c_int = 0;
    const HTTP_METHOD_POST: c_int = 1;

    type HttpEventHandleCb = unsafe extern "C" fn(*mut esp_http_client_event_t) -> c_int;
    type CrtBundleAttachFn = unsafe extern "C" fn(*mut c_void) -> c_int;

    // Only the prefix fields we set are declared; the rest of the struct is
    // zeroed by the caller and ignored by us. esp_http_client reads the full
    // struct, so we must match its real layout. We therefore use the documented
    // field order from esp_http_client.h.
    #[repr(C)]
    struct esp_http_client_config_t {
        url: *const c_char,
        host: *const c_char,
        port: c_int,
        username: *const c_char,
        password: *const c_char,
        auth_type: c_int,
        path: *const c_char,
        query: *const c_char,
        cert_pem: *const c_char,
        cert_len: usize,
        client_cert_pem: *const c_char,
        client_cert_len: usize,
        client_key_pem: *const c_char,
        client_key_len: usize,
        client_key_password: *const c_char,
        client_key_password_len: usize,
        tls_version: c_int,
        user_agent: *const c_char,
        method: c_int,
        timeout_ms: c_int,
        disable_auto_redirect: bool,
        max_redirection_count: c_int,
        max_authorization_retries: c_int,
        event_handler: Option<HttpEventHandleCb>,
        transport_type: c_int,
        buffer_size: c_int,
        buffer_size_tx: c_int,
        user_data: *mut c_void,
        is_async: bool,
        use_global_ca_store: bool,
        skip_cert_common_name_check: bool,
        common_name: *const c_char,
        crt_bundle_attach: Option<CrtBundleAttachFn>,
        keep_alive_enable: bool,
        keep_alive_idle: c_int,
        keep_alive_interval: c_int,
        keep_alive_count: c_int,
        if_name: *mut c_void,
        // Remaining optional fields and addr_type are left out. The C-side ABI
        // guard verifies that they still fit here; zero initialization keeps
        // every omitted option disabled and addr_type at its default value.
        _reserved: [u8; 64],
    }

    // `claw_rs_idf_compat.c` asserts the corresponding ESP-IDF C layout. Keep
    // these assertions in Rust as the other half of that ABI contract.
    const _: [(); 208] = [(); core::mem::size_of::<esp_http_client_config_t>()];
    const _: [(); 56] = [(); core::mem::offset_of!(esp_http_client_config_t, client_key_password)];
    const _: [(); 92] = [(); core::mem::offset_of!(esp_http_client_config_t, event_handler)];
    const _: [(); 96] = [(); core::mem::offset_of!(esp_http_client_config_t, transport_type)];
    const _: [(); 100] = [(); core::mem::offset_of!(esp_http_client_config_t, buffer_size)];
    const _: [(); 104] = [(); core::mem::offset_of!(esp_http_client_config_t, buffer_size_tx)];
    const _: [(); 108] = [(); core::mem::offset_of!(esp_http_client_config_t, user_data)];
    const _: [(); 112] = [(); core::mem::offset_of!(esp_http_client_config_t, is_async)];
    const _: [(); 120] = [(); core::mem::offset_of!(esp_http_client_config_t, crt_bundle_attach)];
    const _: [(); 124] = [(); core::mem::offset_of!(esp_http_client_config_t, keep_alive_enable)];

    extern "C" {
        fn esp_http_client_init(config: *const esp_http_client_config_t) -> *mut c_void;
        fn esp_http_client_set_url(client: *mut c_void, url: *const c_char) -> c_int;
        fn esp_http_client_set_method(client: *mut c_void, method: c_int) -> c_int;
        fn esp_http_client_set_header(
            client: *mut c_void,
            key: *const c_char,
            value: *const c_char,
        ) -> c_int;
        fn esp_http_client_set_post_field(
            client: *mut c_void,
            data: *const c_char,
            len: c_int,
        ) -> c_int;
        fn esp_http_client_set_timeout_ms(client: *mut c_void, timeout_ms: c_int) -> c_int;
        fn esp_http_client_delete_header(client: *mut c_void, key: *const c_char) -> c_int;
        fn esp_http_client_reset_redirect_counter(client: *mut c_void) -> c_int;
        fn claw_rs_http_perform_step(client: *mut c_void) -> c_int;
        fn esp_http_client_get_errno(client: *mut c_void) -> c_int;
        fn esp_http_client_get_status_code(client: *mut c_void) -> c_int;
        fn esp_http_client_close(client: *mut c_void) -> c_int;
        fn esp_http_client_cleanup(client: *mut c_void) -> c_int;
        fn esp_crt_bundle_attach(conf: *mut c_void) -> c_int;
        fn esp_err_to_name(err: c_int) -> *const c_char;
        fn esp_log_level_set(tag: *const c_char, level: c_int);
    }

    fn filter_expected_poll_timeout_logs() {
        if HTTP_POLL_LOGS_FILTERED.swap(true, Ordering::AcqRel) {
            return;
        }
        unsafe {
            // Async `perform` intentionally converts these native timeout
            // paths to EAGAIN/Pending. ESP-IDF logs every such poll at
            // WARN; suppress only those two tags while retaining real errors.
            esp_log_level_set(c"HTTP_CLIENT".as_ptr(), ESP_LOG_ERROR);
            esp_log_level_set(c"transport_base".as_ptr(), ESP_LOG_ERROR);
        }
    }

    struct RequestCtx {
        body: Vec<u8>,
        abort: *const AtomicBool,
        sending_body: bool,
    }

    extern "C" fn http_event_handler(evt: *mut esp_http_client_event_t) -> c_int {
        unsafe {
            let evt = &*evt;
            let ctx = evt.user_data as *mut RequestCtx;
            if ctx.is_null() {
                return ESP_OK;
            }
            let ctx = &mut *ctx;
            if !ctx.abort.is_null() && (*ctx.abort).load(Ordering::Relaxed) {
                return ESP_FAIL;
            }
            if evt.event_id == HTTP_EVENT_HEADERS_SENT {
                ctx.sending_body = true;
            }
            if matches!(
                evt.event_id,
                HTTP_EVENT_ON_HEADER | HTTP_EVENT_ON_STATUS_CODE | HTTP_EVENT_ON_DATA
            ) {
                ctx.sending_body = false;
                let status = esp_http_client_get_status_code(evt.client);
                if evt.event_id == HTTP_EVENT_ON_DATA
                    && evt.data_len > 0
                    && !evt.data.is_null()
                    && !is_intermediate_status(status)
                {
                    let slice =
                        core::slice::from_raw_parts(evt.data as *const u8, evt.data_len as usize);
                    ctx.body.extend_from_slice(slice);
                }
            }
            // `perform` follows redirects internally. Do not let the
            // intermediate response body leak into the final response/stream.
            if evt.event_id == HTTP_EVENT_ON_FINISH {
                ctx.sending_body = false;
                let status = esp_http_client_get_status_code(evt.client);
                if is_intermediate_status(status) {
                    ctx.body.clear();
                }
            }
        }
        ESP_OK
    }

    fn is_redirect_status(status: c_int) -> bool {
        matches!(status, 301 | 302 | 303 | 307 | 308)
    }

    fn is_intermediate_status(status: c_int) -> bool {
        matches!(status, 100..=199) || is_redirect_status(status)
    }

    fn err_name(err: c_int) -> String {
        unsafe {
            let p = esp_err_to_name(err);
            if p.is_null() {
                return format!("{err}");
            }
            std::ffi::CStr::from_ptr(p).to_string_lossy().into_owned()
        }
    }

    fn check_client_call(err: c_int, operation: &'static str) -> Result<(), HttpError> {
        if err == ESP_OK {
            Ok(())
        } else {
            Err(HttpError::RequestFailed(HttpRequestFailure::driver(
                operation,
                err_name(err),
            )))
        }
    }

    fn header_cstring(value: &str, label: &'static str) -> Result<CString, HttpError> {
        CString::new(value).map_err(|_| {
            HttpError::RequestFailed(HttpRequestFailure::HeaderContainsNul { field: label })
        })
    }

    fn body_len_to_c_int(len: usize) -> Result<c_int, HttpError> {
        c_int::try_from(len)
            .map_err(|_| HttpError::RequestFailed(HttpRequestFailure::BodyTooLarge { len }))
    }

    fn timeout_to_c_int(timeout_ms: u32) -> Result<c_int, HttpError> {
        c_int::try_from(timeout_ms).map_err(|_| {
            HttpError::RequestFailed(HttpRequestFailure::TimeoutTooLarge { timeout_ms })
        })
    }

    fn status_code_from_c_int(status: c_int) -> Result<HttpStatusCode, HttpError> {
        let status = u16::try_from(status).map_err(|_| {
            HttpError::RequestFailed(HttpRequestFailure::InvalidStatusCode { status })
        })?;
        Ok(HttpStatusCode::new(status))
    }

    /// Overall wall-clock request deadline, matching the timeout configured on
    /// the ESP-IDF client.
    struct Deadline {
        limit: Option<Instant>,
    }

    impl Deadline {
        fn new(timeout_ms: u32) -> Self {
            let limit = (timeout_ms > 0)
                .then(|| Instant::now().checked_add(Duration::from_millis(u64::from(timeout_ms))))
                .flatten();
            Self { limit }
        }

        fn expired(&self) -> bool {
            self.limit.is_some_and(|limit| Instant::now() >= limit)
        }
    }

    fn timeout_error(timeout_ms: u32) -> HttpError {
        HttpError::RequestFailed(HttpRequestFailure::driver(
            "esp_http_client",
            format!("request timed out after {timeout_ms} ms"),
        ))
    }

    unsafe fn set_header(client: *mut c_void, name: &str, value: &str) -> Result<(), HttpError> {
        let key = header_cstring(name, "header name")?;
        let val = header_cstring(value, "header value")?;
        check_client_call(
            esp_http_client_set_header(client, key.as_ptr(), val.as_ptr()),
            "esp_http_client_set_header",
        )
    }

    fn cancel_raw_request(client: *mut c_void) {
        // ESP-IDF's `esp_http_client_cancel_request()` closes the socket and
        // immediately starts a replacement connection. That is the opposite of
        // what cancellation/drop needs and races TLS cleanup under multi-agent
        // load. Closing is sufficient; the reusable handle reconnects lazily on
        // the next request.
        close_raw_connection(client);
    }

    fn close_raw_connection(client: *mut c_void) {
        unsafe {
            let _ = esp_http_client_close(client);
        }
    }

    enum ActiveRequestState {
        Prepared,
        InFlight,
        Finished,
    }

    struct ActiveRequestGuard {
        client: *mut c_void,
        state: ActiveRequestState,
    }

    impl ActiveRequestGuard {
        fn new(client: *mut c_void) -> Self {
            Self {
                client,
                state: ActiveRequestState::Prepared,
            }
        }

        fn mark_started(&mut self) {
            if matches!(self.state, ActiveRequestState::Prepared) {
                self.state = ActiveRequestState::InFlight;
            }
        }

        fn finish(&mut self) {
            self.state = ActiveRequestState::Finished;
        }

        fn cancel(&mut self) {
            if matches!(self.state, ActiveRequestState::InFlight) {
                cancel_raw_request(self.client);
            }
            self.finish();
        }
    }

    impl Drop for ActiveRequestGuard {
        fn drop(&mut self) {
            if matches!(self.state, ActiveRequestState::InFlight) {
                cancel_raw_request(self.client);
            }
        }
    }

    /// A persistent async-mode `esp_http_client` handle owned by [`EspIdfHttp`].
    ///
    /// Created when [`EspIdfHttp`] is constructed and reused by subsequent requests
    /// (`keep_alive_enable` + `is_async` are set at init). Each request updates
    /// URL, method, headers, timeout, and body before driving either the
    /// blocking compatibility path or async `perform`; the raw
    /// handle itself is torn down only on `Drop`.
    struct EspClient {
        id: usize,
        raw: *mut c_void,
        // `config.user_data` points at this box for the client's whole life; the
        // event handler writes the response body here through that raw pointer,
        // so the box must outlive the client and must not move. `Box` keeps the
        // heap payload pinned even when the `EspClient` value itself is moved.
        ctx: Box<RequestCtx>,
        // Names of the headers this code set on the reused client for the last
        // request. Before the next request we delete exactly these instead of
        // wiping every header, so the User-Agent/Host that
        // `esp_http_client_init` installed survive across requests (matching the
        // fresh-client C transport). Sending no User-Agent trips bot management
        // on some LLM API edges (e.g. DeepSeek behind TencentEdgeOne -> 418).
        applied_headers: Vec<CString>,
    }

    impl Drop for EspClient {
        fn drop(&mut self) {
            unsafe { esp_http_client_cleanup(self.raw) };
        }
    }

    impl EspClient {
        /// Initialize a reusable async-mode keep-alive client. Per-request
        /// options are applied later by [`EspClient::prepare_request`].
        fn new(initial_url: &str) -> Result<EspClient, HttpError> {
            filter_expected_poll_timeout_logs();
            // `url` is parsed/copied by `esp_http_client_init`; it only needs to
            // stay alive until that call returns.
            let url = CString::new(initial_url).map_err(|_| HttpError::InvalidUrl)?;
            let mut ctx = Box::new(RequestCtx {
                body: Vec::with_capacity(4096),
                abort: core::ptr::null(),
                sending_body: false,
            });

            let mut config: esp_http_client_config_t = unsafe { core::mem::zeroed() };
            config.url = url.as_ptr();
            config.event_handler = Some(http_event_handler);
            config.user_data = (&mut *ctx as *mut RequestCtx) as *mut c_void;
            config.buffer_size = 4096;
            config.buffer_size_tx = 4096;
            config.crt_bundle_attach = Some(esp_crt_bundle_attach);
            // Reuse the underlying TCP/TLS connection across requests when the
            // server allows it. Async mode exposes EAGAIN between bounded native
            // operations so the cooperative Session can rotate agents.
            config.keep_alive_enable = true;
            config.is_async = true;

            let raw = unsafe { esp_http_client_init(&config) };
            if raw.is_null() {
                return Err(HttpError::ClientInitFailed);
            }
            let id = NEXT_CLIENT_ID.fetch_add(1, Ordering::Relaxed);
            log::debug!("HTTP diagnostic client={id} created");
            Ok(EspClient {
                id,
                raw,
                ctx,
                applied_headers: Vec::new(),
            })
        }

        /// Set a request header on the reused client and remember its name so
        /// the next request can remove it. Leaves headers we never touch (the
        /// User-Agent/Host from `esp_http_client_init`) in place.
        fn apply_header(&mut self, name: &str, value: &str) -> Result<(), HttpError> {
            unsafe { set_header(self.raw, name, value)? };
            if let Ok(cname) = CString::new(name) {
                if !self
                    .applied_headers
                    .iter()
                    .any(|existing| existing.as_bytes() == cname.as_bytes())
                {
                    self.applied_headers.push(cname);
                }
            }
            Ok(())
        }

        /// Remove the headers set by the previous request. Best-effort: a header
        /// may already be absent. Unlike `esp_http_client_delete_all_headers`,
        /// this preserves the init-time User-Agent/Host.
        fn clear_applied_headers(&mut self) {
            for name in self.applied_headers.drain(..) {
                unsafe { esp_http_client_delete_header(self.raw, name.as_ptr()) };
            }
        }

        /// Apply this request's URL/method/headers/body to the persistent client.
        ///
        /// The returned body buffer must stay alive until the request finishes
        /// because `esp_http_client_set_post_field` stores, rather than copies,
        /// its pointer.
        fn prepare_request(
            &mut self,
            request: &HttpJsonRequest,
            abort: *const AtomicBool,
        ) -> Result<CString, HttpError> {
            self.prepare_base_request(
                request.url,
                request.timeout_ms,
                request.auth,
                request.headers,
                abort,
            )?;

            // `set_post_field` stores the pointer (no copy), so `body` must
            // outlive the blocking perform.
            let body = CString::new(request.body).map_err(|_| HttpError::InvalidBody)?;
            let body_len = body_len_to_c_int(request.body.len())?;

            unsafe {
                check_client_call(
                    esp_http_client_set_method(self.raw, HTTP_METHOD_POST),
                    "esp_http_client_set_method",
                )?;
            }
            // Auth and extra headers were already applied by
            // `prepare_base_request`; only the POST content type is added here.
            self.apply_header("Content-Type", "application/json")?;
            unsafe {
                check_client_call(
                    esp_http_client_set_post_field(self.raw, body.as_ptr(), body_len),
                    "esp_http_client_set_post_field",
                )?;
            }
            Ok(body)
        }

        /// Apply common request fields and clear the response accumulator.
        fn prepare_base_request(
            &mut self,
            url: &str,
            timeout_ms: u32,
            auth: claw_interface::HttpAuth<'_>,
            headers: &[claw_interface::HttpHeader<'_>],
            abort: *const AtomicBool,
        ) -> Result<(), HttpError> {
            self.ctx.body.clear();
            self.ctx.abort = abort;
            self.ctx.sending_body = false;

            // `set_url` copies the string internally; it only needs to live for
            // the duration of the call.
            let url = CString::new(url).map_err(|_| HttpError::InvalidUrl)?;
            let timeout_ms = timeout_to_c_int(timeout_ms)?;

            unsafe {
                check_client_call(
                    esp_http_client_set_url(self.raw, url.as_ptr()),
                    "esp_http_client_set_url",
                )?;
                check_client_call(
                    esp_http_client_set_timeout_ms(self.raw, timeout_ms),
                    "esp_http_client_set_timeout_ms",
                )?;
                check_client_call(
                    esp_http_client_reset_redirect_counter(self.raw),
                    "esp_http_client_reset_redirect_counter",
                )?;
            }
            // Delete only the headers we added last time, preserving the
            // init-time User-Agent/Host, then apply this request's headers.
            self.clear_applied_headers();
            self.set_auth_and_extra_headers(auth, headers)
        }

        fn set_auth_and_extra_headers(
            &mut self,
            auth: claw_interface::HttpAuth<'_>,
            headers: &[claw_interface::HttpHeader<'_>],
        ) -> Result<(), HttpError> {
            if let Some((name, value)) = auth.header() {
                self.apply_header(name, &value)?;
            }
            for header in headers {
                if header.name.is_empty() {
                    continue;
                }
                self.apply_header(header.name, header.value)?;
            }
            Ok(())
        }

        fn prepare_get_request(&mut self, request: &HttpGetRequest<'_>) -> Result<(), HttpError> {
            self.prepare_base_request(
                request.url,
                request.timeout_ms,
                request.auth,
                request.headers,
                core::ptr::null(),
            )?;
            unsafe {
                check_client_call(
                    esp_http_client_set_method(self.raw, HTTP_METHOD_GET),
                    "esp_http_client_set_method",
                )
            }
        }

        /// Run one raw non-blocking transfer step. `Ok(false)` means the
        /// transfer is still in progress; `Ok(true)` means `perform` completed.
        /// An EAGAIN with a non-pending errno is a transport failure.
        fn perform_raw_step(&mut self) -> Result<bool, HttpError> {
            // `esp_http_client_close` leaves the transport's saved socket errno
            // intact. Drain it before starting a new step, then immediately
            // take the errno produced by this step so failures cannot leak
            // across steps or reconnected sockets.
            let _ = unsafe { esp_http_client_get_errno(self.raw) };
            let err = unsafe { claw_rs_http_perform_step(self.raw) };
            let transport_errno = unsafe { esp_http_client_get_errno(self.raw) };
            // IDF 6.1 retains the POST offset after a successful short write,
            // but returns WRITE_DATA rather than EAGAIN when TCP accepted only
            // part of the body without setting errno. Resume the same request
            // on the next cooperative step; closing/retrying truncates every
            // body larger than the socket's send window. Header failures and
            // writes with a real transport error must still fail normally.
            if err == ESP_ERR_HTTP_WRITE_DATA
                && transport_errno == ERRNO_NONE
                && self.ctx.sending_body
            {
                return Ok(false);
            }
            if err == ESP_ERR_HTTP_EAGAIN {
                if matches!(
                    transport_errno,
                    ERRNO_NONE | ERRNO_EAGAIN | ERRNO_EINPROGRESS
                ) {
                    return Ok(false);
                }
                return Err(HttpError::RequestFailed(HttpRequestFailure::driver(
                    "esp_http_client_perform",
                    format!("async transport errno={transport_errno}"),
                )));
            }
            if err != ESP_OK {
                return Err(HttpError::RequestFailed(HttpRequestFailure::driver(
                    "esp_http_client_perform",
                    err_name(err),
                )));
            }
            Ok(true)
        }

        /// Run one non-blocking transfer step for the buffered-response API.
        fn perform_step(&mut self) -> Result<Option<HttpResponse>, HttpError> {
            if !self.perform_raw_step()? {
                return Ok(None);
            }
            let status =
                status_code_from_c_int(unsafe { esp_http_client_get_status_code(self.raw) })?;
            let body = String::from_utf8_lossy(&self.ctx.body).into_owned();
            if !status.is_success() {
                return Err(HttpError::UnexpectedStatus {
                    status,
                    message: parse_error_message_body(&body, status),
                });
            }
            Ok(Some(HttpResponse {
                status_code: status,
                body,
            }))
        }

        /// Cancel the active transfer without destroying the reusable client
        /// handle. Best-effort: cancellation itself reports [`HttpError::Aborted`]
        /// to the caller even if the ESP-IDF helper says there was no active
        /// socket yet.
        fn cancel_active_request(&mut self) {
            cancel_raw_request(self.raw);
        }

        /// Close the active socket after a transport-level failure while keeping
        /// the reusable client handle alive for the next request.
        fn close_failed_connection(&mut self, error: &HttpError) {
            if matches!(error, HttpError::RequestFailed(_)) {
                close_raw_connection(self.raw);
            }
        }

        /// Blocking compatibility path over the async-mode client. This keeps
        /// the single persistent handle model while the sync trait is still
        /// present during the migration.
        fn execute_blocking(
            &mut self,
            request: &HttpJsonRequest,
            abort: &AtomicBool,
        ) -> Result<HttpResponse, HttpError> {
            let result = self.execute_blocking_inner(request, abort);
            // The event callback borrows this flag only for the active request;
            // never leave a caller-owned pointer in a persistent client.
            self.ctx.abort = core::ptr::null();
            result
        }

        fn execute_blocking_inner(
            &mut self,
            request: &HttpJsonRequest,
            abort: &AtomicBool,
        ) -> Result<HttpResponse, HttpError> {
            let _body = self.prepare_request(request, abort as *const _)?;
            let deadline = Deadline::new(request.timeout_ms);
            let mut started = false;
            loop {
                if abort.load(Ordering::Relaxed) {
                    if started {
                        self.cancel_active_request();
                    }
                    return Err(HttpError::Aborted);
                }
                if deadline.expired() {
                    self.cancel_active_request();
                    return Err(timeout_error(request.timeout_ms));
                }
                match self.perform_step() {
                    Ok(Some(response)) => return Ok(response),
                    Ok(None) => {
                        started = true;
                        std::thread::sleep(Duration::from_millis(HTTP_RETRY_DELAY_MS));
                    }
                    Err(error) => {
                        if abort.load(Ordering::Relaxed) {
                            return Err(HttpError::Aborted);
                        }
                        self.close_failed_connection(&error);
                        return Err(error);
                    }
                }
            }
        }

        /// Drive a regular buffered request with ESP-IDF's native async
        /// `perform` API. Each `EAGAIN` yields to the cooperative executor.
        async fn perform_prepared_async(
            &mut self,
            timeout_ms: u32,
            deadline: &Deadline,
            cancel: Cancel<'_>,
        ) -> Result<HttpResponse, HttpError> {
            loop {
                if cancel.is_cancelled() {
                    return Err(HttpError::Aborted);
                }
                if deadline.expired() {
                    return Err(timeout_error(timeout_ms));
                }
                match self.perform_step()? {
                    Some(response) => return Ok(response),
                    None => yield_once().await,
                }
            }
        }

        async fn execute_async(
            &mut self,
            request: &HttpJsonRequest<'_>,
            cancel: Cancel<'_>,
        ) -> Result<HttpResponse, HttpError> {
            if cancel.is_cancelled() {
                return Err(HttpError::Aborted);
            }
            let deadline = Deadline::new(request.timeout_ms);
            let mut retried_after_close = false;
            'connection: loop {
                if cancel.is_cancelled() {
                    return Err(HttpError::Aborted);
                }
                if deadline.expired() {
                    return Err(timeout_error(request.timeout_ms));
                }
                let body = self.prepare_request(request, core::ptr::null())?;
                let mut active = ActiveRequestGuard::new(self.raw);
                active.mark_started();
                let result = self
                    .perform_prepared_async(request.timeout_ms, &deadline, cancel)
                    .await;
                match result {
                    Ok(response) => {
                        active.finish();
                        return Ok(response);
                    }
                    Err(error) => {
                        if matches!(error, HttpError::Aborted) {
                            active.cancel();
                            return Err(error);
                        }
                        if !retried_after_close
                            && matches!(error, HttpError::RequestFailed(_))
                            && !deadline.expired()
                        {
                            // Recover a stale keep-alive connection using the
                            // same handle. Preparation restores the original
                            // URL if a failed exchange had followed redirects.
                            self.close_failed_connection(&error);
                            active.finish();
                            drop(body);
                            drop(active);
                            retried_after_close = true;
                            continue 'connection;
                        }
                        self.close_failed_connection(&error);
                        active.finish();
                        return Err(error);
                    }
                }
            }
        }

        async fn execute_get_async(
            &mut self,
            request: &HttpGetRequest<'_>,
            cancel: Cancel<'_>,
        ) -> Result<HttpResponse, HttpError> {
            if cancel.is_cancelled() {
                return Err(HttpError::Aborted);
            }
            let deadline = Deadline::new(request.timeout_ms);
            let mut retried_after_close = false;
            'connection: loop {
                if cancel.is_cancelled() {
                    return Err(HttpError::Aborted);
                }
                if deadline.expired() {
                    return Err(timeout_error(request.timeout_ms));
                }
                self.prepare_get_request(request)?;
                let mut active = ActiveRequestGuard::new(self.raw);
                active.mark_started();
                let result = self
                    .perform_prepared_async(request.timeout_ms, &deadline, cancel)
                    .await;
                match result {
                    Ok(response) => {
                        active.finish();
                        return Ok(response);
                    }
                    Err(error) => {
                        if matches!(error, HttpError::Aborted) {
                            active.cancel();
                            return Err(error);
                        }
                        if !retried_after_close
                            && matches!(error, HttpError::RequestFailed(_))
                            && !deadline.expired()
                        {
                            self.close_failed_connection(&error);
                            active.finish();
                            drop(active);
                            retried_after_close = true;
                            continue 'connection;
                        }
                        self.close_failed_connection(&error);
                        active.finish();
                        return Err(error);
                    }
                }
            }
        }
    }

    /// RAII slot for one complete LLM request. Waiting is cooperative, so a
    /// queued Agent never blocks the executor thread.
    struct RequestPermit {
        client_id: usize,
    }

    impl RequestPermit {
        fn try_acquire(client_id: usize) -> Option<Self> {
            let active = ACTIVE_REQUESTS.load(Ordering::Acquire);
            if active < REQUEST_LIMIT
                && ACTIVE_REQUESTS
                    .compare_exchange_weak(active, active + 1, Ordering::AcqRel, Ordering::Acquire)
                    .is_ok()
            {
                Some(Self { client_id })
            } else {
                None
            }
        }
    }

    impl Drop for RequestPermit {
        fn drop(&mut self) {
            let previous = ACTIVE_REQUESTS.fetch_sub(1, Ordering::AcqRel);
            debug_assert!(previous > 0);
            log::debug!(
                "HTTP buffered diagnostic client={} permit released active={}",
                self.client_id,
                previous.saturating_sub(1)
            );
        }
    }

    impl EspClient {
        /// Execute a normal non-SSE LLM request and expose the completed JSON
        /// through the existing local byte-stream contract.
        async fn begin_buffered_response<'a>(
            &'a mut self,
            request: &HttpJsonRequest<'_>,
            cancel: Cancel<'a>,
        ) -> Result<(HttpStatusCode, EspHttpByteStream<'a>), HttpError> {
            if cancel.is_cancelled() {
                return Err(HttpError::Aborted);
            }

            let request_body =
                non_streaming_request_body(request.body).ok_or(HttpError::InvalidBody)?;
            let buffered_request = HttpJsonRequest {
                url: request.url,
                body: &request_body,
                auth: request.auth,
                timeout_ms: request.timeout_ms,
                headers: request.headers,
            };

            let queued_at = Instant::now();
            let request_permit = loop {
                if cancel.is_cancelled() {
                    return Err(HttpError::Aborted);
                }
                if let Some(permit) = RequestPermit::try_acquire(self.id) {
                    break permit;
                }
                yield_once().await;
            };
            log::debug!(
                "HTTP buffered diagnostic client={} permit acquired active={} wait_ms={}",
                self.id,
                ACTIVE_REQUESTS.load(Ordering::Acquire),
                queued_at.elapsed().as_millis()
            );

            let started = Instant::now();
            let response = self.execute_async(&buffered_request, cancel).await;
            drop(request_permit);
            let response = response?;
            log::debug!(
                "HTTP buffered diagnostic client={} complete elapsed_ms={} response_bytes={}",
                self.id,
                started.elapsed().as_millis(),
                response.body.len()
            );

            let status = response.status_code;
            Ok((
                status,
                EspHttpByteStream {
                    chunk: Some(response_to_local_sse(&response.body)),
                    cancel,
                    terminated: false,
                    _transport: PhantomData,
                },
            ))
        }
    }

    /// One local compatibility chunk produced after a complete ordinary JSON
    /// response. The lifetime keeps the transport exclusively borrowed until
    /// the caller consumes or drops the chunk.
    pub struct EspHttpByteStream<'a> {
        chunk: Option<Vec<u8>>,
        cancel: Cancel<'a>,
        terminated: bool,
        _transport: PhantomData<&'a mut ()>,
    }

    impl Stream for EspHttpByteStream<'_> {
        type Item = Result<Vec<u8>, HttpError>;

        fn poll_next(self: Pin<&mut Self>, _cx: &mut Context<'_>) -> Poll<Option<Self::Item>> {
            let this = self.get_mut();
            if this.terminated {
                return Poll::Ready(None);
            }
            if this.cancel.is_cancelled() {
                this.terminated = true;
                return Poll::Ready(Some(Err(HttpError::Aborted)));
            }
            match this.chunk.take() {
                Some(chunk) => Poll::Ready(Some(Ok(chunk))),
                None => {
                    this.terminated = true;
                    Poll::Ready(None)
                }
            }
        }
    }

    /// Persistent ESP-IDF HTTP client. Streaming calls use ordinary buffered
    /// provider responses and expose only a local compatibility stream.
    pub struct EspIdfHttp {
        conn: EspClient,
    }

    impl EspIdfHttp {
        /// Create a transport with a configured reusable ESP-IDF client handle.
        ///
        /// ESP-IDF requires an initial URL (or host/path) at
        /// `esp_http_client_init` time. The URL is still overwritten from every
        /// request before transfer, so this does not bind the transport to one
        /// endpoint.
        pub fn new(initial_url: &str) -> Result<Self, HttpError> {
            Ok(Self {
                conn: EspClient::new(initial_url)?,
            })
        }
    }

    impl Default for EspIdfHttp {
        fn default() -> Self {
            match Self::new(DEFAULT_INITIAL_URL) {
                Ok(http) => http,
                Err(_) => std::process::abort(),
            }
        }
    }

    impl blocking::ClawHttp for EspIdfHttp {
        fn post_json(
            &mut self,
            request: &HttpJsonRequest,
            abort: &AtomicBool,
        ) -> Result<HttpResponse, HttpError> {
            self.conn.execute_blocking(request, abort)
        }
    }

    /// Yields once to the executor, then resumes. Lets cooperatively-scheduled
    /// tasks run between `ESP_ERR_HTTP_EAGAIN` retries instead of spinning the
    /// CPU inside a single poll.
    async fn yield_once() {
        struct YieldOnce(bool);
        impl Future for YieldOnce {
            type Output = ();
            fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<()> {
                if self.0 {
                    Poll::Ready(())
                } else {
                    self.0 = true;
                    cx.waker().wake_by_ref();
                    Poll::Pending
                }
            }
        }
        YieldOnce(false).await
    }

    impl ClawHttp for EspIdfHttp {
        fn post_json<'a>(
            &'a mut self,
            request: &'a HttpJsonRequest<'a>,
            cancel: Cancel<'a>,
        ) -> HttpResponseFuture<'a> {
            Box::pin(async move { self.conn.execute_async(request, cancel).await })
        }

        fn get_json<'a>(
            &'a mut self,
            request: &'a HttpGetRequest<'a>,
            cancel: Cancel<'a>,
        ) -> HttpResponseFuture<'a> {
            Box::pin(async move { self.conn.execute_get_async(request, cancel).await })
        }
    }

    impl StreamingHttp for EspIdfHttp {
        type ByteStream<'a>
            = EspHttpByteStream<'a>
        where
            Self: 'a;

        async fn post_json_streaming<'a, 'r>(
            &'a mut self,
            request: &'r HttpJsonRequest<'r>,
            cancel: Cancel<'a>,
        ) -> Result<(HttpStatusCode, Self::ByteStream<'a>), HttpError> {
            self.conn.begin_buffered_response(request, cancel).await
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn streaming_request_is_rewritten_as_regular_json() {
        let body = r#"{"model":"test","stream":true,"stream_options":{"include_usage":true},"messages":[]}"#;
        let rewritten = non_streaming_request_body(body).expect("valid request JSON");
        let root: Value = serde_json::from_str(&rewritten).expect("rewritten request JSON");

        assert_eq!(root.get("stream"), Some(&Value::Bool(false)));
        assert!(root.get("stream_options").is_none());
        assert_eq!(root.get("model").and_then(Value::as_str), Some("test"));
        assert!(root.get("messages").is_some_and(Value::is_array));
    }

    #[test]
    fn openai_regular_response_becomes_one_local_delta() {
        let body = json!({
            "id": "chat-1",
            "choices": [{
                "index": 0,
                "message": {
                    "role": "assistant",
                    "reasoning_content": "think",
                    "content": "answer",
                    "tool_calls": [{
                        "id": "call-1",
                        "type": "function",
                        "function": { "name": "files", "arguments": "{}" },
                    }],
                },
                "finish_reason": "tool_calls",
            }],
            "usage": { "prompt_tokens": 1, "completion_tokens": 2 },
        })
        .to_string();

        let local = String::from_utf8(response_to_local_sse(&body)).expect("local SSE is UTF-8");
        let payload = local
            .lines()
            .next()
            .and_then(|line| line.strip_prefix("data: "))
            .expect("first local data frame");
        let root: Value = serde_json::from_str(payload).expect("local OpenAI frame JSON");
        let delta = &root["choices"][0]["delta"];

        assert_eq!(delta["content"], "answer");
        assert_eq!(delta["reasoning_content"], "think");
        assert_eq!(delta["tool_calls"][0]["function"]["name"], "files");
        assert!(root["choices"][0].get("message").is_none());
        assert!(local.ends_with("data: [DONE]\n\n"));
    }

    #[test]
    fn anthropic_regular_response_becomes_local_content_events() {
        let body = json!({
            "type": "message",
            "content": [
                { "type": "thinking", "thinking": "think" },
                { "type": "text", "text": "answer" },
                {
                    "type": "tool_use",
                    "id": "tool-1",
                    "name": "files",
                    "input": { "path": "/system" },
                },
            ],
            "usage": { "input_tokens": 3, "output_tokens": 4 },
        })
        .to_string();

        let local = String::from_utf8(response_to_local_sse(&body)).expect("local SSE is UTF-8");

        assert!(local.contains("\"type\":\"thinking_delta\""));
        assert!(local.contains("\"type\":\"text_delta\""));
        assert!(local.contains("\"type\":\"input_json_delta\""));
        assert!(local.contains("tool-1"));
        assert!(local.contains("message_stop"));
        assert!(!local.contains("[DONE]"));
    }

    #[test]
    fn malformed_regular_response_is_preserved_for_upper_parser_error() {
        let body = "not-json";
        let local = String::from_utf8(response_to_local_sse(body)).expect("local SSE is UTF-8");

        assert_eq!(local, "data: not-json\n\ndata: [DONE]\n\n");
    }
}
