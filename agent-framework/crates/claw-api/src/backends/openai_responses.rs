//! Stateless OpenAI Responses wire adapter over the shared Rust HTTP runtime.
use super::super::chat_stream::ProviderStream;
use super::super::errors::{ChatError, ClawApiError, InferMediaError, InitError};
use super::super::media::prepare_asset;
use super::super::types::{
    ChatJsonRequest, ChatRequest, ChatTrace, ClawApiConfig, LlmResponse, MediaRequest, ToolCall,
};
use super::shared::{
    media_text, post_prepared, post_prepared_async, post_prepared_stream, single_media_asset,
    BackendContext, PreparedAuth, PreparedRequest,
};
use super::sse::{ProviderSse, ResponsesSse};
use super::BackendImpl;
use claw_interface::http::{
    blocking::ClawHttp as BlockingClawHttp, Cancel, ClawHttp, StreamingHttp,
};
use core::sync::atomic::AtomicBool;
use serde_json::{json, Map, Value};
use std::hash::{Hash, Hasher};
use std::sync::{Arc, Mutex, PoisonError};

const CHAT_PATH: &str = "/responses";

pub(super) struct OpenAiResponses {
    context: BackendContext,
    reasoning: Arc<Mutex<ResponsesReasoning>>,
}

/// Opaque provider items belong to the client and current user turn, rather
/// than the normalized conversation transcript. Never replay them across turns.
#[derive(Default)]
pub(super) struct ResponsesReasoning {
    turn: u64,
    items: Vec<(String, Vec<Value>)>,
}

impl ResponsesReasoning {
    pub(super) fn record(&mut self, output: &Value) {
        let Some(output) = output.as_array() else {
            return;
        };
        let reasoning: Vec<_> = output
            .iter()
            .filter(|item| item.get("type").and_then(Value::as_str) == Some("reasoning"))
            .cloned()
            .collect();
        if reasoning.is_empty() {
            return;
        }
        for call in output
            .iter()
            .filter(|item| item.get("type").and_then(Value::as_str) == Some("function_call"))
        {
            if let Some(id) = call.get("call_id").and_then(Value::as_str) {
                self.items.retain(|(key, _)| key != id);
                self.items.push((id.to_owned(), reasoning.clone()));
            }
        }
    }

    fn prepare(&mut self, history: &[Value], input: &mut Vec<Value>) {
        let user = history
            .iter()
            .rev()
            .find(|message| message.get("role").and_then(Value::as_str) == Some("user"));
        let mut hash = std::collections::hash_map::DefaultHasher::new();
        history
            .iter()
            .rposition(|message| message.get("role").and_then(Value::as_str) == Some("user"))
            .hash(&mut hash);
        user.map(Value::to_string).hash(&mut hash);
        let turn = hash.finish();
        if self.turn != turn {
            self.items.clear();
            self.turn = turn;
        }
        let used: std::collections::HashSet<_> = input
            .iter()
            .filter_map(|item| item.get("call_id").and_then(Value::as_str))
            .collect();
        self.items.retain(|(id, _)| used.contains(id.as_str()));
        let mut emitted = std::collections::HashSet::new();
        let mut converted = Vec::new();
        for item in input.drain(..) {
            if item.get("type").and_then(Value::as_str) == Some("function_call") {
                if let Some((_, reasoning)) = self.items.iter().find(|(id, _)| {
                    item.get("call_id").and_then(Value::as_str) == Some(id.as_str())
                }) {
                    for part in reasoning {
                        // One reasoning item may cover parallel function calls.
                        if emitted.insert(part.to_string()) {
                            converted.push(part.clone());
                        }
                    }
                }
            }
            converted.push(item);
        }
        *input = converted;
    }
}

fn text(item: &Value, key: &str) -> Result<String, ClawApiError> {
    item.get(key)
        .and_then(Value::as_str)
        .map(str::to_owned)
        .ok_or(ClawApiError::Parse)
}

fn content(value: &Value, assistant: bool) -> Result<Value, ClawApiError> {
    if let Some(value) = value.as_str() {
        return Ok(json!([{"type":if assistant {"output_text"} else {"input_text"},"text":value}]));
    }
    let mut parts = Vec::new();
    for part in value.as_array().ok_or(ClawApiError::Parse)? {
        match part.get("type").and_then(Value::as_str) {
            Some("text") => parts.push(json!({"type":if assistant {"output_text"} else {"input_text"},"text":text(part,"text")?})),
            Some("image_url") if !assistant => {
                let url = part.get("image_url").and_then(|image| image.get("url")).and_then(Value::as_str).ok_or(ClawApiError::Parse)?;
                parts.push(json!({"type":"input_image","image_url":url}));
            }
            Some("input_text" | "output_text" | "input_image") => parts.push(part.clone()),
            _ => return Err(ClawApiError::ApiError("unsupported Responses message content")),
        }
    }
    Ok(Value::Array(parts))
}

fn convert_messages(messages: impl Iterator<Item = Value>) -> Result<Vec<Value>, ClawApiError> {
    let mut input = Vec::new();
    for message in messages {
        let role = message
            .get("role")
            .and_then(Value::as_str)
            .ok_or(ClawApiError::Parse)?;
        if role == "tool" {
            let output = message.get("content").ok_or(ClawApiError::Parse)?;
            let output = output
                .as_str()
                .map(str::to_owned)
                .unwrap_or_else(|| output.to_string());
            input.push(json!({"type":"function_call_output","call_id":text(&message,"tool_call_id")?,"output":output}));
            continue;
        }
        if let Some(value) = message.get("content").filter(|value| !value.is_null()) {
            input.push(json!({"role":role,"content":content(value,role == "assistant")?}));
        }
        if let Some(calls) = message.get("tool_calls").and_then(Value::as_array) {
            for call in calls {
                let function = call.get("function").ok_or(ClawApiError::Parse)?;
                input.push(json!({"type":"function_call","call_id":text(call,"id")?,
                    "name":text(function,"name")?,"arguments":text(function,"arguments")?}));
            }
        }
    }
    Ok(input)
}

impl OpenAiResponses {
    fn body(
        &self,
        system: &str,
        messages: &Value,
        reminders: &[Value],
        tools: Option<&str>,
    ) -> Result<Map<String, Value>, ChatError> {
        let history = messages.as_array().ok_or(ClawApiError::Parse)?;
        let mut input = convert_messages(history.iter().chain(reminders).cloned())?;
        self.reasoning
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .prepare(history, &mut input);
        let mut body = Map::new();
        body.insert("model".into(), json!(self.context.model()));
        body.insert("instructions".into(), json!(system));
        body.insert("input".into(), json!(input));
        body.insert(
            self.context.max_tokens_field("max_output_tokens").into(),
            json!(self.context.max_tokens()),
        );
        body.insert("store".into(), json!(false));
        body.insert("include".into(), json!(["reasoning.encrypted_content"]));
        if let Some(effort) = self.context.reasoning_effort() {
            body.insert("reasoning".into(), json!({"effort":effort}));
        }
        if let Some(tools) = tools.filter(|tools| !tools.is_empty()) {
            let tools: Value = serde_json::from_str(tools).map_err(|_| ClawApiError::Parse)?;
            let mut converted = Vec::new();
            for tool in tools.as_array().ok_or(ClawApiError::Parse)? {
                let definition = tool.get("function").ok_or(ClawApiError::Parse)?;
                let mut tool = definition.as_object().ok_or(ClawApiError::Parse)?.clone();
                tool.insert("type".into(), json!("function"));
                converted.push(Value::Object(tool));
            }
            body.insert("tools".into(), json!(converted));
        }
        Ok(body)
    }

    fn prepare(
        &self,
        body: Map<String, Value>,
        trace: Option<ChatTrace>,
    ) -> Result<PreparedRequest, ChatError> {
        Ok(self.context.prepare(
            CHAT_PATH,
            serialize_body(body)?,
            PreparedAuth::Bearer(self.context.api_key().to_owned()),
            self.context.trace_headers(trace),
        ))
    }

    fn prepare_chat(&self, request: &ChatRequest<'_>) -> Result<PreparedRequest, ChatError> {
        let body = self.body(
            request.system_prompt,
            request.messages,
            request.reminders,
            request.tools_json,
        )?;
        self.prepare(body, request.trace)
    }

    fn prepare_stream(&self, request: &ChatRequest<'_>) -> Result<PreparedRequest, ChatError> {
        let mut body = self.body(
            request.system_prompt,
            request.messages,
            request.reminders,
            request.tools_json,
        )?;
        body.insert("stream".into(), json!(true));
        self.prepare(body, request.trace)
    }

    fn prepare_chat_json(
        &self,
        request: &ChatJsonRequest<'_>,
        name: &str,
        schema: &Value,
    ) -> Result<PreparedRequest, ChatError> {
        let mut body = self.body(
            request.system_prompt,
            request.messages,
            request.reminders,
            request.tools_json,
        )?;
        body.insert(
            "text".into(),
            json!({"format":{"type":"json_schema","name":name,"strict":true,"schema":schema}}),
        );
        self.prepare(body, None)
    }

    fn prepare_media(
        &self,
        request: &MediaRequest<'_>,
    ) -> Result<PreparedRequest, InferMediaError> {
        let prompt = request
            .user_prompt
            .filter(|prompt| !prompt.is_empty())
            .ok_or(InferMediaError::IncompleteRequest)?;
        let asset = single_media_asset(request.media)?;
        let prepared = prepare_asset(
            asset,
            self.context.image_remote_url_only(),
            self.context.image_max_bytes(),
        )?;
        let messages = json!([{"role":"user","content":[{"type":"text","text":prompt},
            {"type":"image_url","image_url":{"url":prepared.payload()}}]}]);
        let body = self
            .body(request.system_prompt.unwrap_or(""), &messages, &[], None)
            .map_err(|error| match error {
                ChatError::Api(error) => InferMediaError::Api(error),
                _ => InferMediaError::Api(ClawApiError::Parse),
            })?;
        self.prepare(body, None).map_err(|error| match error {
            ChatError::Api(error) => InferMediaError::Api(error),
            _ => InferMediaError::Api(ClawApiError::Parse),
        })
    }
}

pub(super) fn parse_response(body: &str) -> Result<LlmResponse, ClawApiError> {
    let root: Value = serde_json::from_str(body).map_err(|_| ClawApiError::Parse)?;
    if root.get("error").is_some_and(|error| !error.is_null())
        || matches!(
            root.get("status").and_then(Value::as_str),
            Some("failed" | "incomplete" | "cancelled")
        )
    {
        return Err(ClawApiError::ApiError("Responses request did not complete"));
    }
    let mut output = String::new();
    let mut reasoning = String::new();
    let mut calls = Vec::new();
    for item in root
        .get("output")
        .and_then(Value::as_array)
        .ok_or(ClawApiError::Parse)?
    {
        match item.get("type").and_then(Value::as_str) {
            Some("function_call") => calls.push(ToolCall {
                id: text(item, "call_id")?,
                name: text(item, "name")?,
                arguments_json: text(item, "arguments")?,
            }),
            Some("message") => {
                for block in item
                    .get("content")
                    .and_then(Value::as_array)
                    .ok_or(ClawApiError::Parse)?
                {
                    if let Some(value) = block
                        .get("text")
                        .or_else(|| block.get("refusal"))
                        .and_then(Value::as_str)
                    {
                        output.push_str(value);
                    }
                }
            }
            Some("reasoning") => {
                if let Some(summary) = item.get("summary").and_then(Value::as_array) {
                    for part in summary {
                        if let Some(value) = part.get("text").and_then(Value::as_str) {
                            reasoning.push_str(value);
                        }
                    }
                }
            }
            _ => {}
        }
    }
    if output.is_empty() && reasoning.is_empty() && calls.is_empty() {
        return Err(ClawApiError::EmptyResponse);
    }
    Ok(LlmResponse {
        text: (!output.is_empty()).then_some(output),
        reasoning_content: (!reasoning.is_empty()).then_some(reasoning),
        tool_calls: calls,
        #[cfg(feature = "cache_profile")]
        usage: root.get("usage").map(|usage| crate::types::ProviderUsage {
            input_tokens: usage.get("input_tokens").and_then(Value::as_u64),
            output_tokens: usage.get("output_tokens").and_then(Value::as_u64),
            cache_read_tokens: usage
                .get("input_tokens_details")
                .and_then(|detail| detail.get("cached_tokens"))
                .and_then(Value::as_u64),
            cache_write_tokens: None,
        }),
        ..LlmResponse::default()
    })
}
impl BackendImpl for OpenAiResponses {
    /// `openai_compatible_init`
    fn make(config: &ClawApiConfig) -> Result<Self, InitError> {
        Ok(OpenAiResponses {
            context: BackendContext::from_config(config),
            reasoning: Arc::new(Mutex::new(ResponsesReasoning::default())),
        })
    }

    /// `openai_compatible_chat`
    fn chat<H: BlockingClawHttp>(
        &self,
        http: &mut H,
        request: &ChatRequest,
        abort: &AtomicBool,
    ) -> Result<LlmResponse, ChatError> {
        let prepared = self.prepare_chat(request)?;
        let response = post_prepared(http, &prepared, abort)?;
        let parsed = parse_response(&response.body)?;
        let root: Value = serde_json::from_str(&response.body).map_err(|_| ClawApiError::Parse)?;
        if let Some(output) = root.get("output") {
            self.reasoning
                .lock()
                .unwrap_or_else(PoisonError::into_inner)
                .record(output);
        }
        Ok(parsed)
    }

    fn chat_json<H: BlockingClawHttp>(
        &self,
        http: &mut H,
        request: &ChatJsonRequest<'_>,
        schema_name: &str,
        schema: &Value,
        abort: &AtomicBool,
    ) -> Result<LlmResponse, ChatError> {
        let prepared = self.prepare_chat_json(request, schema_name, schema)?;
        let response = post_prepared(http, &prepared, abort)?;
        let parsed = parse_response(&response.body)?;
        let root: Value = serde_json::from_str(&response.body).map_err(|_| ClawApiError::Parse)?;
        if let Some(output) = root.get("output") {
            self.reasoning
                .lock()
                .unwrap_or_else(PoisonError::into_inner)
                .record(output);
        }
        Ok(parsed)
    }

    /// `openai_compatible_infer_media`
    fn infer_media<H: BlockingClawHttp>(
        &self,
        http: &mut H,
        request: &MediaRequest,
        abort: &AtomicBool,
    ) -> Result<String, InferMediaError> {
        let prepared = self.prepare_media(request)?;
        let response = post_prepared(http, &prepared, abort)?;
        media_text(parse_response(&response.body)?)
    }

    async fn chat_async<H: ClawHttp>(
        &self,
        http: &mut H,
        request: &ChatRequest<'_>,
        cancel: Cancel<'_>,
    ) -> Result<LlmResponse, ChatError> {
        let prepared = self.prepare_chat(request)?;
        let response = post_prepared_async(http, &prepared, cancel).await?;
        let parsed = parse_response(&response.body)?;
        let root: Value = serde_json::from_str(&response.body).map_err(|_| ClawApiError::Parse)?;
        if let Some(output) = root.get("output") {
            self.reasoning
                .lock()
                .unwrap_or_else(PoisonError::into_inner)
                .record(output);
        }
        Ok(parsed)
    }

    async fn chat_json_async<H: ClawHttp>(
        &self,
        http: &mut H,
        request: &ChatJsonRequest<'_>,
        schema_name: &str,
        schema: &Value,
        cancel: Cancel<'_>,
    ) -> Result<LlmResponse, ChatError> {
        let prepared = self.prepare_chat_json(request, schema_name, schema)?;
        let response = post_prepared_async(http, &prepared, cancel).await?;
        let parsed = parse_response(&response.body)?;
        let root: Value = serde_json::from_str(&response.body).map_err(|_| ClawApiError::Parse)?;
        if let Some(output) = root.get("output") {
            self.reasoning
                .lock()
                .unwrap_or_else(PoisonError::into_inner)
                .record(output);
        }
        Ok(parsed)
    }

    async fn infer_media_async<H: ClawHttp>(
        &self,
        http: &mut H,
        request: &MediaRequest<'_>,
        cancel: Cancel<'_>,
    ) -> Result<String, InferMediaError> {
        let prepared = self.prepare_media(request)?;
        let response = post_prepared_async(http, &prepared, cancel).await?;
        media_text(parse_response(&response.body)?)
    }

    async fn chat_stream_async<'h, 'r, H: StreamingHttp>(
        &self,
        http: &'h mut H,
        request: &'r ChatRequest<'r>,
        cancel: Cancel<'h>,
    ) -> Result<ProviderStream<H::ByteStream<'h>>, ChatError> {
        let prepared = self.prepare_stream(request)?;
        post_prepared_stream(
            http,
            &prepared,
            cancel,
            ProviderSse::Responses(ResponsesSse::new(Arc::clone(&self.reasoning))),
        )
        .await
    }
}

fn serialize_body(body: serde_json::Map<String, Value>) -> Result<String, ChatError> {
    serde_json::to_string(&Value::Object(body))
        .map_err(|_| ChatError::Api(ClawApiError::ApiError("out of memory serializing request")))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{ApiAuth, BackendKind};

    fn backend() -> OpenAiResponses {
        OpenAiResponses::make(&ClawApiConfig::new(
            BackendKind::OpenAiResponses,
            "key",
            "model",
            "https://example.invalid/v1",
        ))
        .unwrap()
    }

    #[test]
    fn converts_tools_results_images_and_reminders_to_native_items() {
        let messages = json!([
            {"role":"user","content":[{"type":"text","text":"look"},{"type":"image_url","image_url":{"url":"https://example.invalid/image.jpg"}}]},
            {"role":"assistant","content":null,"tool_calls":[{"id":"call-1","function":{"name":"read","arguments":"{}"}}]},
            {"role":"tool","tool_call_id":"call-1","content":"result"}
        ]);
        let tools =
            json!([{"type":"function","function":{"name":"read","parameters":{"type":"object"}}}])
                .to_string();
        let reminders = [json!({"role":"user","content":"reminder"})];
        let body = backend()
            .body("system", &messages, &reminders, Some(&tools))
            .unwrap();
        assert_eq!(body["input"][0]["content"][1]["type"], "input_image");
        assert_eq!(body["input"][1]["type"], "function_call");
        assert_eq!(body["input"][2]["call_id"], "call-1");
        assert_eq!(body["input"][3]["content"][0]["text"], "reminder");
        assert_eq!(body["tools"][0]["name"], "read");
        assert_eq!(body["max_output_tokens"], 8192);
        assert_eq!(body["store"], false);
        assert!(!body.contains_key("messages"));
    }

    #[test]
    fn parses_mixed_output_and_rejects_incomplete_responses() {
        let response = parse_response(
            &json!({"status":"completed","output":[
                {"type":"reasoning","summary":[{"text":"thinking"}]},
                {"type":"message","content":[{"type":"output_text","text":"hello"}]},
                {"type":"function_call","call_id":"c1","name":"read","arguments":"{}"}
            ]})
            .to_string(),
        )
        .unwrap();
        assert_eq!(response.text.as_deref(), Some("hello"));
        assert_eq!(response.reasoning_content.as_deref(), Some("thinking"));
        assert_eq!(response.tool_calls[0].id, "c1");
        assert!(parse_response(r#"{"status":"incomplete","output":[{"type":"message","content":[{"text":"partial"}]}]}"#).is_err());
        assert!(parse_response(
            r#"{"output":[{"type":"function_call","id":"item-id","name":"read","arguments":"{}"}]}"#
        )
        .is_err());
    }

    #[test]
    fn accepts_explicit_unauthenticated_endpoints() {
        let mut config = ClawApiConfig::new(
            BackendKind::OpenAiResponses,
            "",
            "model",
            "http://localhost/v1",
        );
        assert!(config.validate().is_err());
        config.auth = ApiAuth::None;
        assert!(config.validate().is_ok());
    }
    #[test]
    fn opaque_reasoning_is_replayed_for_tool_rounds_and_cleared_for_new_turns() {
        let backend = backend();
        let first = json!([{"role":"user","content":"question"}]);
        backend.body("system", &first, &[], None).unwrap();
        backend.reasoning.lock().unwrap().record(&json!([
            {"type":"reasoning","id":"r1","encrypted_content":"opaque"},
            {"type":"function_call","call_id":"c1","name":"read","arguments":"{}"}
        ]));
        let history = json!([
            {"role":"user","content":"question"},
            {"role":"assistant","tool_calls":[{"id":"c1","function":{"name":"read","arguments":"{}"}}]},
            {"role":"tool","tool_call_id":"c1","content":"result"}
        ]);
        let body = backend.body("system", &history, &[], None).unwrap();
        assert_eq!(body["input"][1]["encrypted_content"], "opaque");
        assert_eq!(body["input"][2]["type"], "function_call");
        let mut next = history.as_array().unwrap().clone();
        next.push(json!({"role":"user","content":"question"}));
        let body = backend.body("system", &json!(next), &[], None).unwrap();
        assert!(!body["input"]
            .as_array()
            .unwrap()
            .iter()
            .any(|item| item["type"] == "reasoning"));
    }
}
