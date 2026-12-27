import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { setTimeout as delay } from 'node:timers/promises';
import { SourceTextModule } from 'node:vm';
import { Window } from 'happy-dom';

// Exercise the shipped bundle with an in-memory DOM and fake device responses.
// This covers application behavior; it is not a browser layout or keyboard rendering test.
const html = await readFile(new URL('../../dist/index.html', import.meta.url), 'utf8');
const bundle = html.match(/<script type="module"[^>]*>([\s\S]*?)<\/script>/)[1];
const css = [...html.matchAll(/<style[^>]*>([\s\S]*?)<\/style>/g)]
  .map((match) => match[1])
  .join('\n');
const schema = await readFile(new URL('../../src/api/configSchema.ts', import.meta.url), 'utf8');
const components = JSON.parse(schema.match(/COMPONENT_FIELDS = ([\s\S]*?) as const/)[1]);
const groups = JSON.parse(schema.match(/GROUP_FIELDS = ([\s\S]*?) as const/)[1]);
const pageTitles = {
  status: 'System Status',
  basic: 'Basic Settings',
  llm: 'LLM',
  im: 'IM',
  webreq: 'Network & Search Config',
  memory: 'Memory Files',
  services: 'Services',
  files: 'Files',
  schedules: 'Scheduled Tasks',
  rules: 'Event Rules',
};
// Global long-term journal with an update, a tombstone and a torn trailing line.
const MEMORY_JOURNAL = [
  '{"t":"put","id":"g-0","content":"Prefers tea","tags":["preference"],"keywords":[],"source":"manual","seq":0}',
  '{"t":"put","id":"g-1","content":"Lives in Shanghai","tags":[],"keywords":[],"source":"extracted","seq":1}',
  '{"t":"put","id":"g-0","content":"Prefers green tea","tags":["preference"],"keywords":[],"source":"manual","seq":0}',
  '{"t":"del","id":"g-1"}',
  '{"t":"put","id":"g-2","content":"tor',
].join('\n');

async function until(check, label) {
  for (let i = 0; i < 150; ++i) {
    if (check()) return;
    await delay(20);
  }
  assert.fail(`Timed out: ${label}`);
}

async function setup(width, page = 'basic', approval = undefined, config = {}, device = {}) {
  const w = new Window({
    url: `http://device.test/?lang=en#${page}`,
    settings: { disableJavaScriptFileLoading: true, disableCSSFileLoading: true },
  });
  w.happyDOM.setViewport({ width, height: 800 });
  const errors = [];
  w.addEventListener('error', (event) => {
    errors.push(String(event.error ?? event.message));
    event.preventDefault();
  });
  w.confirm = () => true;
  w.marked = { parse: (text) => `<p>${text}</p>` };
  w.DOMPurify = { sanitize: (text) => text };
  w.WebSocket =
    device.webSocket ??
    class {
      static CLOSING = 2;
      readyState = 1;
      send() {}
      close() {
        this.readyState = 3;
      }
    };
  const viewport = new w.EventTarget();
  Object.assign(viewport, { height: 800, width, scale: 1, offsetTop: 0 });
  Object.defineProperty(w, 'visualViewport', { value: viewport });
  const values = Object.fromEntries(
    Object.values(components)
      .flat()
      .map((key) => [key, '']),
  );
  Object.assign(values, {
    ap_behavior: 'keep',
    time_timezone: 'UTC0',
    ui_language: 'en',
    scheduler_enabled: 'true',
    time_sync_enabled: 'true',
    mcp_server_enabled: 'true',
    llm_backend_type: 'openai_compatible',
    llm_model: 'demo',
    llm_base_url: 'https://example.invalid',
    llm_api_key: '********',
    llm_auth_type: 'bearer',
    llm_timeout_ms: '120000',
    llm_max_tokens: '8192',
    llm_default_image_max_bytes: '524288',
    llm_reasoning_effort: 'medium',
    llm_supports_vision: 'false',
    llm_image_remote_url_only: 'false',
    qq_msg_type: '0',
    search_provider: 'brave',
    wechat_base_url: 'https://example.invalid',
    wechat_cdn_base_url: 'https://example.invalid',
    ...config,
  });
  const revisions = Object.fromEntries(Object.keys(components).map((key) => [key, 0]));
  const metadata = () => ({
    providers: Object.keys(components).map((id) => ({
      id,
      group: Object.keys(groups).find((group) => groups[group].includes(components[id][0])),
      fields: components[id],
      available: true,
      apply_mode: id === 'lua_modules' ? 'restart' : 'runtime',
      revision: revisions[id],
      active_revision: revisions[id],
      state: 'applied',
      error: '',
    })),
  });
  const requests = [];
  let holdWrite;
  let statusHandler;
  let uploadHandler;
  let modelResponse = () => ({ models: ['model-b', 'model-a'], truncated: false });
  let operation = 0;
  const respond = (value, status = 200) =>
    new w.Response(typeof value === 'string' ? value : JSON.stringify(value), {
      status,
      headers: { 'Content-Type': typeof value === 'string' ? 'text/plain' : 'application/json' },
    });
  w.fetch = async (input, options = {}) => {
    const url = new URL(String(input), w.location.href);
    assert.equal(
      url.hostname,
      'device.test',
      'Tests must not contact a real device or external service',
    );
    const path = url.pathname;
    requests.push({
      path,
      search: url.search,
      method: options.method ?? 'GET',
      body: options.body,
    });
    if (device.fetch) {
      const custom = await device.fetch({ path, url, options, respond, metadata, values });
      if (custom) return custom;
    }
    if (path === '/api/llm/models') {
      const result = await modelResponse(JSON.parse(options.body));
      return respond(result.body ?? result, result.status ?? 200);
    }
    if (path === '/api/status') {
      if (statusHandler) {
        const custom = await statusHandler();
        if (custom) return custom;
      }
      return respond({
        board: 'esp_box_3',
        firmware_version: '0.1.0-test',
        runtime_ready: true,
        boot_id: 'ui-test',
        wifi_connected: true,
        ip: '192.0.2.1',
        ap_active: false,
        ap_ssid: '',
        ap_ip: '',
        wifi_mode: 'sta',
        storage_base_path: '/data',
        memory: {
          internal_free: 150000,
          internal_min_free: 100000,
          internal_largest_block: 70000,
          psram_free: 10000000,
          http_stack_free: 9000,
        },
        automation: { router: true, scheduler: true },
      });
    }
    if (path === '/api/automation/rules')
      return respond({
        revision: '1',
        rules: [
          {
            id: 'morning_notify',
            match: { event_type: 'schedule', event_key: 'morning' },
            consume_on_match: true,
            actions: [
              { type: 'im_send', input: { channel: 'web', chat_id: 'one', message: 'Hi' } },
            ],
          },
        ],
      });
    if (path === '/api/automation/schedules')
      return respond({
        enabled: true,
        now_ms: '1790000000000',
        items: [
          {
            id: 'morning',
            enabled: true,
            kind: 'cron',
            start_at_ms: '0',
            end_at_ms: '0',
            interval_ms: '0',
            cron_expr: '0 9 * * *',
            max_runs: 0,
            event_type: 'schedule',
            event_key: 'morning',
            source_channel: 'time',
            chat_id: '',
            content_type: 'trigger',
            session_policy: 'trigger',
            text: 'morning',
            payload_json: '{}',
            status: 'scheduled',
            next_fire_ms: '1790010000000',
            last_fire_ms: '0',
            last_success_ms: '0',
            last_error_code: 0,
            run_count: 0,
            missed_count: 0,
          },
        ],
      });
    if (path === '/api/config') {
      if (options.method === 'POST') {
        const patch = JSON.parse(options.body);
        Object.assign(values, patch);
        ++operation;
        return respond(
          { operation_id: operation, done: true, ok: true, error: '', _meta: metadata() },
          202,
        );
      }
      return respond({ ...values, _meta: metadata() });
    }
    // Per-kind memory stores are created lazily, so a fresh device has no such directory.
    if (path === '/api/files' && options.method === 'DELETE') return respond({ ok: true });
    if (path === '/api/files' && url.searchParams.get('path') === '/agent/long_term/a')
      return respond('Directory not found', 404);
    if (path === '/api/files')
      return respond({
        path: url.searchParams.get('path'),
        entries: [{ name: 'user.md', path: '/agent/profile/user.md', is_dir: false, size: 10 }],
        next_offset: null,
      });
    if (path === '/api/files/upload') {
      if (holdWrite) await holdWrite;
      if (uploadHandler) {
        const result = await uploadHandler(url, options.body);
        if (result?.status && result.status >= 400)
          return respond(result.body ?? '', result.status);
      }
      return respond({ ok: true });
    }
    if (path === '/files/agent/long_term/g/memory_records.jsonl') return respond(MEMORY_JOURNAL);
    if (path.startsWith('/files/')) return respond('Original memory text');
    if (path === '/api/wechat/login/status') return respond({ active: false, completed: false });
    if (path === '/api/webim/sessions')
      return respond({
        items: [
          {
            session: 'one',
            title: 'First conversation',
            source: 'web',
            alias: '',
            chat_id: '',
            activity_order: 1,
            reply_channel: 'web',
            can_send: true,
            run_state: 'idle',
          },
        ],
        has_more: false,
        next_cursor: 0,
        boot_id: 'ui-test',
      });
    if (path === '/api/webim/send') {
      const { text } = JSON.parse(options.body);
      if (approval && !['确认 4821', '取消'].includes(text))
        return respond({ error: 'invalid_request' }, 400);
      approval = undefined;
      return respond({ boot_id: 'ui-test', session_id: 1 }, 202);
    }
    if (path === '/api/webim/sessions/one/messages')
      return respond({
        approval,
        messages: [{ seq: 1, role: 'assistant', text: 'Hello' }],
        total: 1,
        revision: 1,
        has_more: false,
        next_before: 0,
        run_state: 'idle',
        boot_id: 'ui-test',
      });
    throw new Error(`Missing fake response: ${path}`);
  };
  w.XMLHttpRequest = class {
    upload = {};
    status = 0;
    responseText = '';
    open(method, url) {
      this._method = method;
      this._url = String(url);
    }
    getResponseHeader(name) {
      return name.toLowerCase() === 'content-type' ? 'application/json' : null;
    }
    async send(body) {
      const url = new URL(this._url, w.location.href);
      requests.push({ path: url.pathname, search: url.search, method: this._method, body });
      const size = body?.size ?? 0;
      this.upload.onprogress?.({
        loaded: Math.floor(size / 2),
        total: size,
        lengthComputable: size > 0,
      });
      if (holdWrite) await holdWrite;
      if (uploadHandler) {
        const result = await uploadHandler(url, body);
        if (result?.networkError) {
          this.onerror?.();
          return;
        }
        if (result?.status && result.status >= 400) {
          this.status = result.status;
          this.responseText =
            typeof result.body === 'string' ? result.body : JSON.stringify(result.body ?? {});
          this.onload?.();
          return;
        }
      }
      this.status = 200;
      this.responseText = JSON.stringify({ ok: true });
      this.onload?.();
    }
  };
  w.document.head.innerHTML = `<style>${css}</style>`;
  w.document.body.innerHTML = '<div id="root"></div>';
  try {
    const module = new SourceTextModule(bundle, {
      context: w,
      initializeImportMeta(meta) {
        meta.url = w.location.href;
        meta.resolve = (specifier) => new URL(specifier, w.location.href).href;
      },
    });
    await module.link((specifier) => {
      throw new Error(`Unexpected external module: ${specifier}`);
    });
    await module.evaluate();
    await until(
      () => w.document.querySelector('.shell-header, .setup-card'),
      'application mounted',
    );
  } catch (error) {
    await w.happyDOM.abort();
    w.close();
    throw new Error(`${error.message}\n${errors.join('\n')}`, { cause: error });
  }
  await delay(60);
  return {
    w,
    errors,
    requests,
    values,
    viewport,
    modelResponse(handler) {
      modelResponse = handler;
    },
    holdWrites(promise) {
      holdWrite = promise;
    },
    setStatusHandler(handler) {
      statusHandler = handler;
    },
    setUploadHandler(handler) {
      uploadHandler = handler;
    },
    async close() {
      await w.happyDOM.abort();
      w.close();
    },
  };
}

export { pageTitles, setup, until };
