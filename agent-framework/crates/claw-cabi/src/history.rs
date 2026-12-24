//! Web IM counts visible messages, not turns or tool records.
use serde::Serialize;
use serde_json::Value;
use std::borrow::Cow;
use std::ffi::CString;
use std::io::{self, Write};

pub(crate) const MAX_MESSAGES: usize = 50;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum RenderError {
    ExceedsBudget,
    OutOfMemory,
}

#[derive(Serialize)]
struct Message<'a> {
    seq: usize,
    role: &'a str,
    text: Cow<'a, str>,
}

#[derive(Serialize)]
struct Page<'a> {
    messages: Vec<Message<'a>>,
    total: usize,
    has_more: bool,
    next_before: usize,
    run_state: &'static str,
}

fn parts(content: &Value) -> impl Iterator<Item = &str> {
    content
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|p| p.get("text")?.as_str())
}

fn visible(message: &Value) -> Option<(&str, &Value)> {
    let role = message.get("role")?.as_str()?;
    if !matches!(role, "user" | "assistant") {
        return None;
    }
    let content = message.get("content")?;
    let mut texts = parts(content);
    // Two empty text parts still produce a newline.
    let first = content.as_str().or_else(|| texts.next())?;
    (!first.is_empty() || texts.next().is_some()).then_some((role, content))
}

// Enforce the caller's wire budget while escaping, including space for C's NUL.
struct Output {
    bytes: Vec<u8>,
    capacity: usize,
}

impl Write for Output {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        let needed = self.bytes.len().saturating_add(bytes.len());
        if needed >= self.capacity {
            return Err(io::ErrorKind::InvalidData.into());
        }
        if needed >= self.bytes.capacity() {
            let target = self
                .bytes
                .capacity()
                .max(128)
                .saturating_mul(2)
                .max(needed.saturating_add(1))
                .min(self.capacity);
            self.bytes
                .try_reserve_exact(target.saturating_sub(self.bytes.len()))
                .map_err(|_| io::ErrorKind::OutOfMemory)?;
        }
        self.bytes.extend_from_slice(bytes);
        Ok(bytes.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn is_detached_result_continuation(text: &str) -> bool {
    let (rest, expected_body_prefix) = if let Some(rest) =
        text.strip_prefix("[detached:results]\n\n[detached:completed]\ntool: ")
    {
        (rest, "result:\n")
    } else if let Some(rest) = text.strip_prefix("[detached:results]\n\n[detached:failed]\ntool: ")
    {
        (rest, "error:\n")
    } else {
        return false;
    };
    let Some((tool, rest)) = rest.split_once("\ncall_id: ") else {
        return false;
    };
    if tool.is_empty() || tool.contains('\n') {
        return false;
    }
    let Some((call_id, body)) = rest.split_once('\n') else {
        return false;
    };
    !call_id.contains('\n') && body.starts_with(expected_body_prefix)
}

pub(crate) fn render(
    history: &[Value],
    active: bool,
    before: usize,
    limit: usize,
    capacity: usize,
) -> Result<CString, RenderError> {
    let total = history.iter().filter_map(visible).count();
    let end = if before == 0 {
        total
    } else {
        before.saturating_sub(1).min(total)
    };
    let start = end.saturating_sub(limit);
    let mut messages = Vec::new();
    messages
        .try_reserve_exact(end.saturating_sub(start))
        .map_err(|_| RenderError::OutOfMemory)?;
    let mut remaining = capacity;
    for (index, (role, content)) in history
        .iter()
        .filter_map(visible)
        .enumerate()
        .take(end)
        .skip(start)
    {
        let text = if let Some(text) = content.as_str() {
            Cow::Borrowed(text)
        } else {
            let len = parts(content)
                .fold(0usize, |n, s| n.saturating_add(s.len()).saturating_add(1))
                .saturating_sub(1);
            if len >= remaining {
                return Err(RenderError::ExceedsBudget);
            }
            let mut text = String::new();
            text.try_reserve_exact(len)
                .map_err(|_| RenderError::OutOfMemory)?;
            for (i, part) in parts(content).enumerate() {
                if i != 0 {
                    text.push('\n');
                }
                text.push_str(part);
            }
            Cow::Owned(text)
        };
        remaining = remaining
            .checked_sub(text.len())
            .ok_or(RenderError::ExceedsBudget)?;
        let role = if role == "user" && is_detached_result_continuation(&text) {
            "tool_continuation"
        } else {
            role
        };
        messages.push(Message {
            seq: index.saturating_add(1),
            role,
            text,
        });
    }
    let mut out = Output {
        bytes: Vec::new(),
        capacity,
    };
    let page = Page {
        messages,
        total,
        has_more: start > 0,
        next_before: start.saturating_add(1),
        run_state: if active { "running" } else { "idle" },
    };
    serde_json::to_writer(&mut out, &page).map_err(|e| match e.io_error_kind() {
        Some(io::ErrorKind::OutOfMemory) => RenderError::OutOfMemory,
        _ => RenderError::ExceedsBudget,
    })?;
    CString::new(out.bytes).map_err(|_| RenderError::ExceedsBudget)
}

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::indexing_slicing)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn a_cursor_before_the_first_visible_message_returns_an_empty_page() {
        let log = [json!({"role":"user","content":"first"})];
        let page = render(&log, false, 1, MAX_MESSAGES, 256).unwrap();
        let data: Value = serde_json::from_slice(page.as_bytes()).unwrap();
        assert_eq!(data["messages"], json!([]));
        assert_eq!(data["total"], 1);
        assert_eq!(data["has_more"], false);
        assert_eq!(data["next_before"], 1);
    }

    #[test]
    fn page_cursor_counts_only_visible_messages_and_budget_includes_nul() {
        let log = [
            json!({"role":"user","content":"first"}),
            json!({"role":"tool","content":"ignored"}),
            json!({"role":"assistant","content":""}),
            json!({"role":"assistant","content":[{"text":"中"},{"image":{}},{"text":"\""}]}),
            json!({"role":"user","content":"last"}),
        ];
        let page = render(&log, true, 0, 2, 4096).unwrap();
        let size = page.as_bytes_with_nul().len();
        assert_eq!(render(&log, true, 0, 2, size).unwrap(), page);
        assert!(render(&log, true, 0, 2, size.saturating_sub(1)).is_err());
        let data: Value = serde_json::from_slice(page.as_bytes()).unwrap();
        assert_eq!(
            data["messages"][0],
            json!({"seq":2,"role":"assistant","text":"中\n\""})
        );
        assert_eq!(data["total"], 3);
        assert_eq!(data["run_state"], "running");
        assert_eq!(data["next_before"], 2);
        let older = render(&log, false, 2, 2, 4096).unwrap();
        let data: Value = serde_json::from_slice(older.as_bytes()).unwrap();
        assert_eq!(
            data["messages"],
            json!([{"seq":1,"role":"user","text":"first"}])
        );
        assert_eq!(data["has_more"], false);
    }

    #[test]
    fn detached_result_continuations_use_tool_continuation_role() {
        let log = [
            json!({"role":"user","content":"[detached:results] What does this mean?"}),
            json!({"role":"user","content":"[detached:results]\n\n[detached:completed]\ntool: lua_exec\ncall_id: one\nresult:\n{\"ok\":true}"}),
            json!({"role":"user","content":"[detached:results]\n\n[detached:failed]\ntool: lua_run\ncall_id: two\nerror:\nfailed"}),
            json!({"role":"user","content":"[detached:results]\n\n[detached:completed]\ntool: lua_exec\ncall_id: one\nerror:\nmismatched"}),
            json!({"role":"user","content":"[detached:results]\n\n[detached:failed]\ntool: lua_run\ncall_id: two\nresult:\nmismatched"}),
            json!({"role":"assistant","content":"[detached:results]\n\n[detached:failed]\ntool: lua_run\ncall_id: two\nerror:\nfailed"}),
        ];
        let page = render(&log, false, 0, MAX_MESSAGES, 4096).unwrap();
        let data: Value = serde_json::from_slice(page.as_bytes()).unwrap();
        let roles: Vec<_> = data["messages"]
            .as_array()
            .unwrap()
            .iter()
            .map(|m| m["role"].as_str().unwrap())
            .collect();
        assert_eq!(
            roles,
            vec![
                "user",
                "tool_continuation",
                "tool_continuation",
                "user",
                "user",
                "assistant"
            ]
        );
    }
}
