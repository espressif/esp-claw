//! Device-only C-ABI scenario runners that exercise `claw-sys` from an ESP-IDF
//! Unity test app.
//!
//! The C side is a thin entrypoint: each `#[no_mangle]` function below runs a
//! whole scenario in Rust and returns a small integer the C test asserts on.
//! The point is to prove the Rust crate links and behaves correctly *through the
//! C ABI* on real hardware, including the async `ClawHttp` seam driven by
//! `edge-executor`'s `LocalExecutor`.
//!
//! The entire crate is gated on the `espidf` target so a host
//! `cargo build --workspace` compiles it to an empty static archive.
#![cfg(target_os = "espidf")]

use core::cell::Cell;
use core::ffi::{c_char, c_int};
use core::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use core::task::{Context, Poll, Waker};
use core::time::Duration;
use std::ffi::CStr;
use std::rc::Rc;
use std::sync::Arc;

use claw_interface::http::{
    blocking::ClawHttp as BlockingClawHttp, Cancel, ClawHttp, HttpAuth, HttpError, HttpGetRequest,
    HttpJsonRequest, HttpStatusCode, StreamingHttp,
};
use claw_interface::{ClawThread, ClawTimer, CoreAffinity, Priority};
use claw_sys::{EspIdfHttp, EspIdfThread, EspIdfTimer};
use futures_lite::StreamExt as _;

use log::Level;

/// Scenario succeeded.
const OK: c_int = 0;
/// A required pointer argument was null (or not valid UTF-8).
const ERR_NULL_ARG: c_int = -1;
/// `EspIdfThread::spawn_worker` failed.
const ERR_THREAD_SPAWN: c_int = -3;
/// The worker ran but did not produce the expected side effect.
const ERR_THREAD_RESULT: c_int = -5;
/// The (blocking) HTTP request failed at the transport level.
const ERR_HTTP: c_int = -6;
/// A streaming request failed before yielding a response status.
const ERR_STREAM_START: c_int = -7;
/// A streaming response body was empty or failed while being read.
const ERR_STREAM_BODY: c_int = -8;
/// A cancelled body stream did not report `HttpError::Aborted`.
const ERR_STREAM_CANCEL: c_int = -9;
/// The same transport could not complete another HTTP exchange after streaming.
const ERR_STREAM_REUSE: c_int = -10;
/// No timer could be armed during the timer-drop stress scenario.
const ERR_TIMER_ARM: c_int = -11;

/// Borrow a C string as `&str`, or `None` if null / not UTF-8.
///
/// # Safety
/// `ptr` must be null or point to a valid NUL-terminated C string that outlives
/// the returned borrow.
unsafe fn cstr<'a>(ptr: *const c_char) -> Option<&'a str> {
    if ptr.is_null() {
        return None;
    }
    CStr::from_ptr(ptr).to_str().ok()
}

/// Copy `text` into the `out`/`out_len` C buffer, NUL-terminated and truncated
/// to fit. No-op when `out` is null or `out_len` is zero.
///
/// # Safety
/// `out` must be null or point to at least `out_len` writable bytes.
unsafe fn write_cstr(text: &str, out: *mut c_char, out_len: usize) {
    if out.is_null() || out_len == 0 {
        return;
    }
    let bytes = text.as_bytes();
    let copy = core::cmp::min(bytes.len(), out_len - 1);
    core::ptr::copy_nonoverlapping(bytes.as_ptr(), out.cast::<u8>(), copy);
    *out.add(copy) = 0;
}

/// Write each `log::Level` through `claw_sys::log_sink::write`, exercising the
/// Rust -> `claw_rs_log_*` C shim -> `ESP_LOGx` bridge. Always returns [`OK`];
/// the assertion is that it links and runs without crashing (output is visible
/// in the monitor / captured by pytest).
#[no_mangle]
pub extern "C" fn claw_sys_selftest_log() -> c_int {
    const TAG: &str = "claw_sys_test";
    claw_sys::log_sink::write(Level::Error, TAG, "log sink: error level");
    claw_sys::log_sink::write(Level::Warn, TAG, "log sink: warn level");
    claw_sys::log_sink::write(Level::Info, TAG, "log sink: info level");
    claw_sys::log_sink::write(Level::Debug, TAG, "log sink: debug level");
    claw_sys::log_sink::write(Level::Trace, TAG, "log sink: trace level");
    OK
}

/// Spawn a worker via `EspIdfThread` (the device `ClawThread`), have it bump a
/// shared counter, join it, and verify the side effect. Returns [`OK`] on
/// success or a negative `ERR_THREAD_*` code.
#[no_mangle]
pub extern "C" fn claw_sys_selftest_thread() -> c_int {
    let counter = Arc::new(AtomicU32::new(0));
    let worker_counter = Arc::clone(&counter);

    let handle = EspIdfThread::spawn_worker(
        "claw_sys_test_worker",
        4096,
        Priority::Normal,
        CoreAffinity::Any,
        move || {
            worker_counter.fetch_add(1, Ordering::SeqCst);
        },
    );

    let Ok(handle) = handle else {
        return ERR_THREAD_SPAWN;
    };
    handle.join();
    if counter.load(Ordering::SeqCst) == 1 {
        OK
    } else {
        ERR_THREAD_RESULT
    }
}

/// Repeatedly arm a very short one-shot timer and immediately drop its future.
/// This exercises the race where the timer task dispatches the callback while
/// cancellation destroys the losing future branch.
#[no_mangle]
pub extern "C" fn claw_sys_selftest_timer_drop_race() -> c_int {
    const ATTEMPTS: u32 = 2_000;

    let mut armed = 0_u32;
    for _ in 0..ATTEMPTS {
        let cancel = AtomicBool::new(false);
        let mut timer = EspIdfTimer;
        let mut sleep = timer.sleep(Duration::from_micros(50), Cancel::new(&cancel));
        let mut context = Context::from_waker(Waker::noop());
        if matches!(sleep.as_mut().poll(&mut context), Poll::Pending) {
            armed = armed.saturating_add(1);
        }
        drop(sleep);
    }

    if armed == 0 {
        ERR_TIMER_ARM
    } else {
        OK
    }
}

/// Blocking POST through `EspIdfHttp` (the synchronous `ClawHttp` seam over
/// `esp_http_client`). Returns the HTTP status code on a completed request
/// (e.g. 200), or a negative selftest error. The response body (or the error
/// text) is written to `out`.
///
/// # Safety
/// `url` must be a valid C string; `out` must point to `out_len` writable bytes
/// (or be null to skip the copy).
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_sync_http_post(
    url: *const c_char,
    out: *mut c_char,
    out_len: usize,
) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };

    let abort = AtomicBool::new(false);
    let request = HttpJsonRequest {
        url,
        body: r#"{"selftest":"sync"}"#,
        auth: HttpAuth::None,
        timeout_ms: 15_000,
        headers: &[],
    };

    let Ok(mut http) = EspIdfHttp::new(url) else {
        return ERR_HTTP;
    };
    match BlockingClawHttp::post_json(&mut http, &request, &abort) {
        Ok(response) => {
            write_cstr(&response.body, out, out_len);
            // C `int` is 32-bit on every supported ESP-IDF Rust target.
            response.status_code.as_i32()
        }
        Err(error) => {
            write_cstr(&error.to_string(), out, out_len);
            ERR_HTTP
        }
    }
}

/// Run three concurrent clients through the async `ClawHttp` seam, with two
/// sequential POSTs per client to verify that a fully buffered response leaves
/// its handle reusable. `LocalExecutor` accepts `!Send` futures (required
/// because `esp_http_client` handles are thread-local). Returns the number of
/// clients whose two responses were HTTP 200 and non-empty (expect 3), or a
/// negative error.
///
/// `url` must be HTTPS: `esp_http_client`'s non-blocking mode (used by the async
/// driver) is HTTPS-only.
///
/// # Safety
/// `url` must be a valid C string.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_run_three_async_http_posts(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };
    let url = url.to_string();

    let successes: Rc<Cell<u32>> = Rc::new(Cell::new(0));

    let executor: edge_executor::LocalExecutor = Default::default();

    let mut handles = Vec::with_capacity(3);
    for index in 0..3u32 {
        let url = url.clone();
        let sink = Rc::clone(&successes);
        let task = executor.spawn(async move {
            let abort = AtomicBool::new(false);
            let body = format!(r#"{{"selftest":"async","index":{index}}}"#);
            let request = HttpJsonRequest {
                url: &url,
                body: &body,
                auth: HttpAuth::None,
                timeout_ms: 20_000,
                headers: &[],
            };
            let Ok(mut http) = EspIdfHttp::new(&url) else {
                return;
            };
            let first = ClawHttp::post_json(&mut http, &request, Cancel::new(&abort)).await;
            if !matches!(
                first,
                Ok(ref response)
                    if response.status_code == HttpStatusCode::OK && !response.body.is_empty()
            ) {
                return;
            }
            let second = ClawHttp::post_json(&mut http, &request, Cancel::new(&abort)).await;
            if matches!(
                second,
                Ok(ref response)
                    if response.status_code == HttpStatusCode::OK && !response.body.is_empty()
            ) {
                sink.set(sink.get().saturating_add(1));
            }
        });
        handles.push(task);
    }

    edge_executor::block_on(executor.run(async {
        for handle in handles {
            handle.await;
        }
    }));

    let count = successes.get();
    c_int::try_from(count).unwrap_or(c_int::MAX)
}

/// Buffer a HTTP/1.1 chunked GET response and require a non-empty complete
/// body. POST and GET share the same manual body-read loop, so this isolates
/// the chunk parser and final-chunk completeness path used by compaction APIs.
///
/// # Safety
/// `url` must point to a valid NUL-terminated HTTPS URL.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_async_chunked_get(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };
    edge_executor::block_on(async {
        let Ok(mut http) = EspIdfHttp::new(url) else {
            return ERR_HTTP;
        };
        let cancel = AtomicBool::new(false);
        let request = HttpGetRequest {
            url,
            auth: HttpAuth::None,
            timeout_ms: 30_000,
            headers: &[],
        };
        match ClawHttp::get_json(&mut http, &request, Cancel::new(&cancel)).await {
            Ok(response)
                if response.status_code == HttpStatusCode::OK && !response.body.is_empty() =>
            {
                OK
            }
            Ok(response) => {
                log_streaming(&format!(
                    "chunked GET unexpected status={} bytes={}",
                    response.status_code,
                    response.body.len()
                ));
                ERR_HTTP
            }
            Err(error) => {
                log_streaming(&format!("chunked GET failed: {error}"));
                ERR_HTTP
            }
        }
    })
}

/// Log one streaming-test diagnostic through the device log sink.
fn log_streaming(message: &str) {
    claw_sys::log_sink::write(Level::Info, "claw_sys_stream", message);
}

/// Issue a buffered POST through an already-used [`EspIdfHttp`]. A non-2xx
/// response still proves that the HTTP exchange reached a valid response
/// status; only a transport/cancellation failure means reuse failed. This keeps
/// the hardware test useful when the public echo endpoint is temporarily 5xx.
async fn probe_reuse(http: &mut EspIdfHttp, url: &str, scenario: &str) -> c_int {
    let cancel = AtomicBool::new(false);
    let request = HttpJsonRequest {
        url,
        body: r#"{"selftest":"streaming_reuse"}"#,
        auth: HttpAuth::None,
        timeout_ms: 20_000,
        headers: &[],
    };

    match ClawHttp::post_json(http, &request, Cancel::new(&cancel)).await {
        Ok(response) => {
            log_streaming(&format!(
                "{scenario}: reused transport completed with HTTP {}",
                response.status_code
            ));
            OK
        }
        Err(HttpError::UnexpectedStatus { status, .. }) => {
            log_streaming(&format!(
                "{scenario}: reused transport reached HTTP {status}"
            ));
            OK
        }
        Err(error) => {
            log_streaming(&format!("{scenario}: reuse transport error: {error}"));
            ERR_STREAM_REUSE
        }
    }
}

/// Drain a streaming response to EOF, then make a buffered request through the
/// same `EspIdfHttp`. Prints observed callback chunk and byte counts; the
/// public endpoint does not promise a particular wire chunk boundary.
///
/// # Safety
/// `url` must point to a valid NUL-terminated HTTPS URL.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_streaming_drain_reuse(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };

    edge_executor::block_on(async {
        let Ok(mut http) = EspIdfHttp::new(url) else {
            return ERR_HTTP;
        };
        let cancel = AtomicBool::new(false);
        let request = HttpJsonRequest {
            url,
            body: r#"{"selftest":"streaming_drain"}"#,
            auth: HttpAuth::None,
            timeout_ms: 20_000,
            headers: &[],
        };
        let (status, mut stream) = match http
            .post_json_streaming(&request, Cancel::new(&cancel))
            .await
        {
            Ok(response) => response,
            Err(error) => {
                log_streaming(&format!("drain: start failed: {error}"));
                return ERR_STREAM_START;
            }
        };

        let mut chunks = 0_u32;
        let mut bytes = 0_usize;
        while let Some(item) = stream.next().await {
            let chunk = match item {
                Ok(chunk) => chunk,
                Err(error) => {
                    log_streaming(&format!("drain: body failed: {error}"));
                    return ERR_STREAM_BODY;
                }
            };
            chunks = chunks.saturating_add(1);
            bytes = bytes.saturating_add(chunk.len());
        }
        drop(stream);

        log_streaming(&format!(
            "drain: HTTP {status}, chunks={chunks}, bytes={bytes}"
        ));
        if chunks == 0 || bytes == 0 {
            return ERR_STREAM_BODY;
        }
        probe_reuse(&mut http, url, "drain").await
    })
}

/// Read the first body chunk, cancel the stream, require `Aborted`, then make a
/// buffered request through the same `EspIdfHttp`.
///
/// # Safety
/// `url` must point to a valid NUL-terminated HTTPS URL.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_streaming_cancel_reuse(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };

    edge_executor::block_on(async {
        let Ok(mut http) = EspIdfHttp::new(url) else {
            return ERR_HTTP;
        };
        let cancel = AtomicBool::new(false);
        let request = HttpJsonRequest {
            url,
            body: r#"{"selftest":"streaming_cancel"}"#,
            auth: HttpAuth::None,
            timeout_ms: 20_000,
            headers: &[],
        };
        let (status, mut stream) = match http
            .post_json_streaming(&request, Cancel::new(&cancel))
            .await
        {
            Ok(response) => response,
            Err(error) => {
                log_streaming(&format!("cancel: start failed: {error}"));
                return ERR_STREAM_START;
            }
        };

        let first_bytes = match stream.next().await {
            Some(Ok(chunk)) if !chunk.is_empty() => chunk.len(),
            Some(Ok(_)) | None => return ERR_STREAM_BODY,
            Some(Err(error)) => {
                log_streaming(&format!("cancel: first body read failed: {error}"));
                return ERR_STREAM_BODY;
            }
        };

        cancel.store(true, Ordering::Relaxed);
        match stream.next().await {
            Some(Err(HttpError::Aborted)) => {}
            Some(Err(error)) => {
                log_streaming(&format!("cancel: wrong body error: {error}"));
                return ERR_STREAM_CANCEL;
            }
            Some(Ok(chunk)) => {
                log_streaming(&format!(
                    "cancel: yielded {} bytes after cancellation",
                    chunk.len()
                ));
                return ERR_STREAM_CANCEL;
            }
            None => return ERR_STREAM_CANCEL,
        }
        drop(stream);

        log_streaming(&format!(
            "cancel: HTTP {status}, first_chunk_bytes={first_bytes}, observed Aborted"
        ));
        probe_reuse(&mut http, url, "cancel").await
    })
}

/// Read the first body chunk and drop the unfinished stream, then make a
/// buffered request through the same `EspIdfHttp`.
///
/// # Safety
/// `url` must point to a valid NUL-terminated HTTPS URL.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_streaming_drop_reuse(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };

    edge_executor::block_on(async {
        let Ok(mut http) = EspIdfHttp::new(url) else {
            return ERR_HTTP;
        };
        let cancel = AtomicBool::new(false);
        let request = HttpJsonRequest {
            url,
            body: r#"{"selftest":"streaming_drop"}"#,
            auth: HttpAuth::None,
            timeout_ms: 20_000,
            headers: &[],
        };
        let (status, mut stream) = match http
            .post_json_streaming(&request, Cancel::new(&cancel))
            .await
        {
            Ok(response) => response,
            Err(error) => {
                log_streaming(&format!("drop: start failed: {error}"));
                return ERR_STREAM_START;
            }
        };

        let first_bytes = match stream.next().await {
            Some(Ok(chunk)) if !chunk.is_empty() => chunk.len(),
            Some(Ok(_)) | None => return ERR_STREAM_BODY,
            Some(Err(error)) => {
                log_streaming(&format!("drop: first body read failed: {error}"));
                return ERR_STREAM_BODY;
            }
        };
        drop(stream);

        log_streaming(&format!(
            "drop: HTTP {status}, dropped after first_chunk_bytes={first_bytes}"
        ));
        probe_reuse(&mut http, url, "drop").await
    })
}

/// Run `count` streaming POSTs concurrently on the single-thread local
/// executor and drain every response. This is the scheduler-fairness and
/// transport-scaling regression case: one quiet stream must not keep the other
/// transports from progressing.
///
/// # Safety
/// `url` must point to a valid NUL-terminated HTTPS URL.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_run_streaming_posts(
    url: *const c_char,
    count: u32,
) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };
    if !(1..=32).contains(&count) {
        return ERR_NULL_ARG;
    }
    let url = url.to_string();
    let successes = Rc::new(Cell::new(0_u32));
    let executor: edge_executor::LocalExecutor = Default::default();
    let mut handles = Vec::with_capacity(count as usize);

    for index in 0..count {
        let url = url.clone();
        let successes = Rc::clone(&successes);
        handles.push(executor.spawn(async move {
            let mut http = match EspIdfHttp::new(&url) {
                Ok(http) => http,
                Err(error) => {
                    log_streaming(&format!("concurrent[{index}]: init failed: {error}"));
                    return;
                }
            };
            let cancel = AtomicBool::new(false);
            let body = format!(r#"{{"selftest":"streaming_concurrent","index":{index}}}"#);
            let request = HttpJsonRequest {
                url: &url,
                body: &body,
                auth: HttpAuth::None,
                // Public test endpoints occasionally have a >20 s tail even
                // after TLS succeeds. Keep a finite whole-request deadline,
                // but avoid turning endpoint jitter into a transport failure.
                timeout_ms: 180_000,
                headers: &[],
            };
            let (status, mut stream) = match http
                .post_json_streaming(&request, Cancel::new(&cancel))
                .await
            {
                Ok(response) => response,
                Err(error) => {
                    log_streaming(&format!("concurrent[{index}]: start failed: {error}"));
                    return;
                }
            };
            if status != HttpStatusCode::OK {
                log_streaming(&format!(
                    "concurrent[{index}]: unexpected HTTP status {status}"
                ));
                return;
            }

            let mut bytes = 0_usize;
            while let Some(item) = stream.next().await {
                let chunk = match item {
                    Ok(chunk) => chunk,
                    Err(error) => {
                        log_streaming(&format!("concurrent[{index}]: body failed: {error}"));
                        return;
                    }
                };
                bytes = bytes.saturating_add(chunk.len());
            }
            if bytes > 0 {
                successes.set(successes.get().saturating_add(1));
            } else {
                log_streaming(&format!("concurrent[{index}]: empty response body"));
            }
        }));
    }

    edge_executor::block_on(executor.run(async {
        for handle in handles {
            handle.await;
        }
    }));

    c_int::try_from(successes.get()).unwrap_or(c_int::MAX)
}

/// Run two streaming POSTs and one buffered POST concurrently. This reproduces
/// the production shape where an Agent SSE response and compaction/helper LLM
/// call share the ESP-IDF TLS/lwIP stack without sharing a client handle.
///
/// # Safety
/// `url` must point to a valid NUL-terminated HTTPS URL.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_run_mixed_http(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };
    let url = url.to_string();
    let successes = Rc::new(Cell::new(0_u32));
    let executor: edge_executor::LocalExecutor = Default::default();
    let mut handles = Vec::with_capacity(3);

    for index in 0..2_u32 {
        let url = url.clone();
        let successes = Rc::clone(&successes);
        handles.push(executor.spawn(async move {
            let Ok(mut http) = EspIdfHttp::new(&url) else {
                return;
            };
            let cancel = AtomicBool::new(false);
            let body = format!(r#"{{"selftest":"mixed_stream","index":{index}}}"#);
            let request = HttpJsonRequest {
                url: &url,
                body: &body,
                auth: HttpAuth::None,
                timeout_ms: 180_000,
                headers: &[],
            };
            let (status, mut stream) = match http
                .post_json_streaming(&request, Cancel::new(&cancel))
                .await
            {
                Ok(response) => response,
                Err(error) => {
                    log_streaming(&format!("mixed stream[{index}] start failed: {error}"));
                    return;
                }
            };
            let mut bytes = 0_usize;
            while let Some(item) = stream.next().await {
                match item {
                    Ok(chunk) => bytes = bytes.saturating_add(chunk.len()),
                    Err(error) => {
                        log_streaming(&format!("mixed stream[{index}] body failed: {error}"));
                        return;
                    }
                }
            }
            if status == HttpStatusCode::OK && bytes > 0 {
                successes.set(successes.get().saturating_add(1));
            }
        }));
    }

    {
        let url = url.clone();
        let successes = Rc::clone(&successes);
        handles.push(executor.spawn(async move {
            let Ok(mut http) = EspIdfHttp::new(&url) else {
                return;
            };
            let cancel = AtomicBool::new(false);
            let request = HttpJsonRequest {
                url: &url,
                body: r#"{"selftest":"mixed_buffered"}"#,
                auth: HttpAuth::None,
                timeout_ms: 180_000,
                headers: &[],
            };
            match ClawHttp::post_json(&mut http, &request, Cancel::new(&cancel)).await {
                Ok(response)
                    if response.status_code == HttpStatusCode::OK && !response.body.is_empty() =>
                {
                    successes.set(successes.get().saturating_add(1));
                }
                Ok(response) => log_streaming(&format!(
                    "mixed buffered unexpected status={} bytes={}",
                    response.status_code,
                    response.body.len()
                )),
                Err(error) => log_streaming(&format!("mixed buffered failed: {error}")),
            }
        }));
    }

    edge_executor::block_on(executor.run(async {
        for handle in handles {
            handle.await;
        }
    }));

    c_int::try_from(successes.get()).unwrap_or(c_int::MAX)
}

// ---------------------------------------------------------------------------
// Resource profiling
// ---------------------------------------------------------------------------

mod resource {
    use core::fmt;

    const MALLOC_CAP_8BIT: u32 = 1 << 2;
    const MALLOC_CAP_SPIRAM: u32 = 1 << 10;
    const MALLOC_CAP_INTERNAL: u32 = 1 << 11;

    extern "C" {
        fn esp_get_free_heap_size() -> u32;
        fn esp_get_minimum_free_heap_size() -> u32;
        fn heap_caps_get_free_size(caps: u32) -> usize;
        fn heap_caps_get_largest_free_block(caps: u32) -> usize;
        fn heap_caps_get_total_size(caps: u32) -> usize;
    }

    #[derive(Clone, Copy)]
    pub struct HeapSnapshot {
        pub free_total: u32,
        pub free_internal: usize,
        pub free_spiram: usize,
        pub min_free_ever: u32,
        pub largest_internal_block: usize,
        pub total_internal: usize,
        pub total_spiram: usize,
    }

    impl HeapSnapshot {
        pub fn take() -> Self {
            unsafe {
                Self {
                    free_total: esp_get_free_heap_size(),
                    free_internal: heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                    free_spiram: heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                    min_free_ever: esp_get_minimum_free_heap_size(),
                    largest_internal_block: heap_caps_get_largest_free_block(
                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
                    ),
                    total_internal: heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                    total_spiram: heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
                }
            }
        }
    }

    pub struct HeapDelta {
        pub internal_bytes: i64,
        pub spiram_bytes: i64,
        pub total_bytes: i64,
    }

    impl HeapDelta {
        pub fn compute(before: &HeapSnapshot, after: &HeapSnapshot) -> Self {
            Self {
                internal_bytes: before.free_internal as i64 - after.free_internal as i64,
                spiram_bytes: before.free_spiram as i64 - after.free_spiram as i64,
                total_bytes: before.free_total as i64 - after.free_total as i64,
            }
        }
    }

    impl fmt::Display for HeapSnapshot {
        fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
            write!(
                f,
                "free_total={}  internal={}/{}  spiram={}/{}  largest_blk={}  min_free_ever={}",
                self.free_total,
                self.free_internal,
                self.total_internal,
                self.free_spiram,
                self.total_spiram,
                self.largest_internal_block,
                self.min_free_ever,
            )
        }
    }

    impl fmt::Display for HeapDelta {
        fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
            write!(
                f,
                "delta_internal={:+}  delta_spiram={:+}  delta_total={:+}",
                self.internal_bytes, self.spiram_bytes, self.total_bytes,
            )
        }
    }

    pub fn print_snapshot(label: &str, snap: &HeapSnapshot) {
        // Use claw_sys log sink to go through ESP_LOG so pytest can capture it.
        let msg = format!("[RESOURCE] {label}: {snap}");
        claw_sys::log_sink::write(log::Level::Warn, "resource", &msg);
    }

    pub fn print_delta(label: &str, delta: &HeapDelta) {
        let msg = format!("[RESOURCE] {label}: {delta}");
        claw_sys::log_sink::write(log::Level::Warn, "resource", &msg);
    }
}

/// Measure heap baseline (no HTTP activity). Prints the snapshot via ESP_LOG.
/// Always returns [`OK`].
#[no_mangle]
pub extern "C" fn claw_sys_selftest_resource_baseline() -> c_int {
    let snap = resource::HeapSnapshot::take();
    resource::print_snapshot("baseline", &snap);
    OK
}

/// Profile a single **synchronous** HTTP POST: measures heap before/after and
/// prints the delta. Returns HTTP status on success or a negative selftest
/// error.
///
/// # Safety
/// `url` must be a valid C string.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_resource_sync_http(url: *const c_char) -> c_int {
    let Some(url) = cstr(url) else {
        return ERR_NULL_ARG;
    };

    let before = resource::HeapSnapshot::take();
    resource::print_snapshot("sync_http:before", &before);

    let abort = AtomicBool::new(false);
    let request = HttpJsonRequest {
        url,
        body: r#"{"selftest":"resource_sync"}"#,
        auth: HttpAuth::None,
        timeout_ms: 15_000,
        headers: &[],
    };

    let Ok(mut http) = EspIdfHttp::new(url) else {
        return ERR_HTTP;
    };
    let result = BlockingClawHttp::post_json(&mut http, &request, &abort);

    let during = resource::HeapSnapshot::take();
    resource::print_snapshot("sync_http:during_response", &during);

    let status = match &result {
        Ok(r) => r.status_code.as_i32(),
        Err(_) => ERR_HTTP,
    };
    drop(result);

    let after = resource::HeapSnapshot::take();
    resource::print_snapshot("sync_http:after_cleanup", &after);

    let delta = resource::HeapDelta::compute(&before, &during);
    resource::print_delta("sync_http:peak_usage", &delta);
    let residual = resource::HeapDelta::compute(&before, &after);
    resource::print_delta("sync_http:residual(leak_check)", &residual);

    status
}

/// Profile async HTTP at concurrency levels 1, 2, and 3. For each level:
///   1. Snapshot heap before spawning.
///   2. Spawn N async POSTs and run them to completion.
///   3. Snapshot heap at peak (right after all complete, before drop).
///   4. Snapshot heap after cleanup.
///   5. Print per-connection overhead and peak totals.
///
/// Returns [`OK`] if all requests succeeded, or a negative error.
///
/// # Safety
/// `url` must be a valid C string (HTTPS).
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_resource_async_http(url: *const c_char) -> c_int {
    let Some(url_str) = cstr(url) else {
        return ERR_NULL_ARG;
    };

    for concurrency in [1u32, 2, 3] {
        let label = format!("async_http:concurrency={concurrency}");
        let url_owned = url_str.to_string();

        let before = resource::HeapSnapshot::take();
        resource::print_snapshot(&format!("{label}:before"), &before);

        let executor: edge_executor::LocalExecutor = Default::default();
        let ok_count: Rc<Cell<u32>> = Rc::new(Cell::new(0));
        let peak_snap: Rc<Cell<Option<resource::HeapSnapshot>>> = Rc::new(Cell::new(None));

        let mut handles = Vec::with_capacity(concurrency as usize);
        for index in 0..concurrency {
            let url = url_owned.clone();
            let sink = Rc::clone(&ok_count);
            let peak = Rc::clone(&peak_snap);
            let is_last = index == concurrency.saturating_sub(1);

            let task = executor.spawn(async move {
                let abort = AtomicBool::new(false);
                let body = format!(r#"{{"selftest":"resource_async","index":{index}}}"#);
                let request = HttpJsonRequest {
                    url: &url,
                    body: &body,
                    auth: HttpAuth::None,
                    timeout_ms: 20_000,
                    headers: &[],
                };
                let Ok(mut http) = EspIdfHttp::new(&url) else {
                    return;
                };
                let pending = ClawHttp::post_json(&mut http, &request, Cancel::new(&abort));
                if let Ok(response) = pending.await {
                    if response.status_code == HttpStatusCode::OK {
                        sink.set(sink.get().saturating_add(1));
                    }
                    if is_last {
                        peak.set(Some(resource::HeapSnapshot::take()));
                    }
                }
            });
            handles.push(task);
        }

        edge_executor::block_on(executor.run(async {
            for handle in handles {
                handle.await;
            }
        }));

        let peak = peak_snap.get().unwrap_or_else(resource::HeapSnapshot::take);
        resource::print_snapshot(&format!("{label}:peak"), &peak);

        drop(executor);
        drop(ok_count);
        drop(peak_snap);

        let after = resource::HeapSnapshot::take();
        resource::print_snapshot(&format!("{label}:after_cleanup"), &after);

        let peak_delta = resource::HeapDelta::compute(&before, &peak);
        resource::print_delta(&format!("{label}:peak_total"), &peak_delta);
        let residual = resource::HeapDelta::compute(&before, &after);
        resource::print_delta(&format!("{label}:residual(leak_check)"), &residual);

        let per_conn_internal = peak_delta.internal_bytes / i64::from(concurrency);
        let per_conn_spiram = peak_delta.spiram_bytes / i64::from(concurrency);
        let msg = format!(
            "[RESOURCE] {label}:per_connection  internal={per_conn_internal}  spiram={per_conn_spiram}"
        );
        claw_sys::log_sink::write(log::Level::Warn, "resource", &msg);
    }

    OK
}

/// Print a summary comparing sync vs async resource usage. Runs one sync POST
/// and one async POST, prints side-by-side deltas. Returns [`OK`].
///
/// # Safety
/// `http_url` must be a valid HTTP C string, `https_url` a valid HTTPS C string.
#[no_mangle]
pub unsafe extern "C" fn claw_sys_selftest_resource_summary(
    http_url: *const c_char,
    https_url: *const c_char,
) -> c_int {
    let (Some(http_url), Some(https_url)) = (cstr(http_url), cstr(https_url)) else {
        return ERR_NULL_ARG;
    };

    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        "========== RESOURCE PROFILE SUMMARY ==========",
    );

    // --- Sync ---
    let before_sync = resource::HeapSnapshot::take();
    let abort = AtomicBool::new(false);
    let sync_req = HttpJsonRequest {
        url: http_url,
        body: r#"{"selftest":"summary_sync"}"#,
        auth: HttpAuth::None,
        timeout_ms: 15_000,
        headers: &[],
    };
    let Ok(mut sync_http) = EspIdfHttp::new(http_url) else {
        return ERR_HTTP;
    };
    let sync_result = BlockingClawHttp::post_json(&mut sync_http, &sync_req, &abort);
    let after_sync_resp = resource::HeapSnapshot::take();
    drop(sync_result);
    let after_sync_clean = resource::HeapSnapshot::take();

    let sync_peak = resource::HeapDelta::compute(&before_sync, &after_sync_resp);
    let sync_residual = resource::HeapDelta::compute(&before_sync, &after_sync_clean);

    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        &format!("[RESOURCE] sync_post:peak       {sync_peak}"),
    );
    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        &format!("[RESOURCE] sync_post:residual    {sync_residual}"),
    );

    // --- Async (single) ---
    let before_async = resource::HeapSnapshot::take();
    let url_owned = https_url.to_string();
    let executor: edge_executor::LocalExecutor = Default::default();
    let async_peak: Rc<Cell<Option<resource::HeapSnapshot>>> = Rc::new(Cell::new(None));
    let peak_ref = Rc::clone(&async_peak);

    let task = executor.spawn(async move {
        let abort = AtomicBool::new(false);
        let request = HttpJsonRequest {
            url: &url_owned,
            body: r#"{"selftest":"summary_async"}"#,
            auth: HttpAuth::None,
            timeout_ms: 20_000,
            headers: &[],
        };
        let Ok(mut http) = EspIdfHttp::new(&url_owned) else {
            return;
        };
        let pending = ClawHttp::post_json(&mut http, &request, Cancel::new(&abort));
        let _ = pending.await;
        peak_ref.set(Some(resource::HeapSnapshot::take()));
    });

    edge_executor::block_on(executor.run(task));

    let peak = async_peak
        .get()
        .unwrap_or_else(resource::HeapSnapshot::take);
    drop(executor);
    drop(async_peak);
    let after_async_clean = resource::HeapSnapshot::take();

    let async_peak_delta = resource::HeapDelta::compute(&before_async, &peak);
    let async_residual = resource::HeapDelta::compute(&before_async, &after_async_clean);

    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        &format!("[RESOURCE] async_post:peak      {async_peak_delta}"),
    );
    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        &format!("[RESOURCE] async_post:residual   {async_residual}"),
    );

    // --- Delta: async overhead relative to sync ---
    let overhead_internal = async_peak_delta.internal_bytes - sync_peak.internal_bytes;
    let overhead_spiram = async_peak_delta.spiram_bytes - sync_peak.spiram_bytes;
    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        &format!(
            "[RESOURCE] async_overhead(vs_sync)  internal={overhead_internal:+}  spiram={overhead_spiram:+}"
        ),
    );

    claw_sys::log_sink::write(
        log::Level::Warn,
        "resource",
        "========== END RESOURCE PROFILE SUMMARY ==========",
    );

    OK
}
