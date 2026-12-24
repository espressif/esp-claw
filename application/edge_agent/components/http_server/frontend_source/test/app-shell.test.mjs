import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { setTimeout as delay } from 'node:timers/promises';
import { SourceTextModule } from 'node:vm';
import { Window } from 'happy-dom';

// Exercise the shipped bundle with an in-memory DOM and fake device responses.
// This covers application behavior; it is not a browser layout or keyboard rendering test.
const html = await readFile(new URL('../dist/index.html', import.meta.url), 'utf8');
const bundle = html.match(/<script type="module"[^>]*>([\s\S]*?)<\/script>/)[1];
const css = [...html.matchAll(/<style[^>]*>([\s\S]*?)<\/style>/g)]
  .map((match) => match[1])
  .join('\n');
const schema = await readFile(new URL('../src/api/configSchema.ts', import.meta.url), 'utf8');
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
  w.WebSocket = class {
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
    requests.push({ path, search: url.search, method: options.method ?? 'GET', body: options.body });
    if (device.fetch) {
      const custom = await device.fetch({ path, url, options, respond });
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
        if (result?.status && result.status >= 400) return respond(result.body ?? '', result.status);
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
      if (approval && !['确认 4821', '取消'].includes(text)) return respond({ error: 'invalid_request' }, 400);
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

for (const width of [360, 1440])
  test(`All pages mount and preserve one shell at ${width}px`, async () => {
    const app = await setup(width);
    try {
      for (const page of [
        'status',
        'basic',
        'llm',
        'im',
        'webreq',
        'memory',
        'services',
        'files',
        'schedules',
        'rules',
        'webim',
      ]) {
        app.w.location.hash = page;
        await until(
          () =>
            page === 'webim'
              ? app.w.document.querySelector('.web-chat')
              : app.w.document.querySelector('.page-header-title')?.textContent ===
                pageTitles[page],
          `${page} mounted`,
        );
        await delay(60);
        assert.equal(app.w.document.querySelectorAll('.shell-header').length, 1, page);
        if (page === 'status') {
          assert.match(app.w.document.body.textContent, /esp_box_3/);
          assert.match(app.w.document.body.textContent, /0\.1\.0-test/);
        }
        if (page === 'webim') assert.ok(app.w.document.querySelector('.chat-input'));
        if (page === 'schedules')
          assert.match(app.w.document.body.textContent, /Handled by\s*morning_notify/);
        if (page === 'rules')
          assert.match(app.w.document.body.textContent, /Triggered by\s*morning/);
        assert.deepEqual(app.errors, [], page);
      }
      app.w.location.hash = 'start';
      await until(() => app.w.document.querySelector('.setup-body'), 'setup wizard scroller');
      assert.ok(app.w.document.querySelector('.setup-actions'));
      assert.deepEqual(app.errors, []);
    } finally {
      await app.close();
    }
  });

test('Dialogs close on backdrop clicks but not on drags that end on the backdrop', async () => {
  const app = await setup(1440, 'schedules');
  try {
    const { w } = app;
    const newTask = () =>
      [...w.document.querySelectorAll('.page-header button')].find(
        (button) => button.textContent.includes('New task') && !button.disabled,
      );
    await until(newTask, 'schedules loaded');
    newTask().click();
    await until(() => w.document.querySelector('dialog[open] input'), 'editor opened');
    const dialog = w.document.querySelector('dialog[open]');
    const backdrop = { bubbles: true, clientX: -5, clientY: -5 };
    const input = dialog.querySelector('input');
    input.dispatchEvent(new w.PointerEvent('pointerdown', { bubbles: true }));
    dialog.dispatchEvent(new w.MouseEvent('click', backdrop));
    await delay(20);
    assert.equal(dialog.open, true, 'drag from inside must keep the dialog open');
    dialog.dispatchEvent(new w.PointerEvent('pointerdown', backdrop));
    dialog.dispatchEvent(new w.MouseEvent('click', backdrop));
    await until(() => !w.document.querySelector('dialog[open]'), 'backdrop click closes');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('LLM settings and wizard use only the credential providers offered by firmware', async () => {
  for (const supported of [false, true]) {
    const app = await setup(390, 'llm', undefined, {
      llm_endpoint_provider: supported ? 'static' : undefined,
    });
    try {
      const doc = app.w.document;
      const button = (name) => [...doc.querySelectorAll('button')].find((item) => item.textContent === name);
      const trial = () => button('Trial (OpenAI + Qwen)');
      await until(() => button('OpenAI'), 'LLM settings loaded');
      assert.equal(!!trial(), supported);
      if (supported) {
        trial().click();
        assert.match(doc.body.textContent, /device-chat/);
        assert.equal(doc.querySelector('input[type=password]'), null);
        await until(() => button('Save Tab') && !button('Save Tab').disabled, 'Trial save enabled');
        button('Save Tab').click();
        await until(() => app.values.llm_endpoint_provider === 'trial', 'Trial applied');
        assert.equal(app.values.llm_api_key, '');
        assert.equal(app.values.llm_base_url, '');
        assert.equal(app.values.llm_auth_type, '');
        assert.equal(app.values.llm_model, 'device-chat');
        assert.equal(app.values.llm_backend_type, 'openai_compatible');
      }
      app.w.location.hash = 'start';
      await until(() => doc.querySelector('.setup-body') && button('OpenAI'), 'wizard loaded');
      assert.equal(!!trial(), supported);
      if (supported) {
        assert.match(doc.body.textContent, /device-chat/);
        button('OpenAI').click();
        assert.equal(doc.querySelector('input[type=password]').value, '');
      }
      assert.deepEqual(app.errors, []);
    } finally {
      await app.close();
    }
  }
});

test('Mobile edits mount the save bar outside the page scroller', async () => {
  const app = await setup(390);
  try {
    await until(
      () => app.w.document.querySelectorAll('.form-field input').length > 0,
      'settings loaded',
    );
    assert.equal(app.w.document.querySelector('.app-footer .save-panel'), null);
    const input = app.w.document.querySelector('.form-field input');
    input.value = 'new-network';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    await until(() => app.w.document.querySelector('.app-footer .save-panel'), 'save bar');
    assert.equal(app.w.document.querySelector('.app-main .save-panel'), null);
    const discard = [...app.w.document.querySelectorAll('.app-footer button')].find((button) =>
      button.textContent.includes('Discard'),
    );
    assert.ok(discard);
    discard.click();
    await until(
      () => !app.w.document.querySelector('.app-footer .save-panel'),
      'save bar dismissed',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Web IM keeps ordinary drafts and confirms the current operation by text only', async () => {
  for (const text of ['确认 4821', '取消']) {
    const app = await setup(390, 'webim', { request_id: 4294967295, code: 4821, api: 'app.remove', arguments: '{"app_id":"weather"}' });
    try {
      if (text === '取消') {
        Object.defineProperty(app.w, 'sessionStorage', { get() { throw new Error('Storage disabled'); } });
      }
      const prompt = () => app.w.document.querySelector('[data-role="approval"]');
      await until(() => prompt()?.textContent.includes('weather'), 'operation prompt');
      assert.ok(prompt().textContent.includes('确认 4821'));
      assert.equal(prompt().querySelector('button'), null);
      const input = app.w.document.querySelector('.chat-input');
      const send = value => {
        input.value = value;
        input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
        app.w.document.querySelector('.chat-send').click();
      };
      for (const value of ['why?', '确认 4820']) {
        send(value);
        await until(() => !app.w.document.querySelector('.chat-send').disabled, 'reply rejected');
        assert.equal(input.value, value);
        assert.ok(prompt());
      }
      send(text);
      await until(() => !prompt(), 'decision accepted');
      const posts = app.requests.filter(r => r.method === 'POST');
      assert.equal(posts.length, 3);
      assert.ok(posts.every(r => r.path === '/api/webim/send'));
      const bodies = posts.map(r => JSON.parse(r.body));
      assert.equal(new Set(bodies.map(b => b.client_message_id)).size, 3);
      assert.equal(new Set(bodies.map(b => b.client_id)).size, 1);
      assert.match(bodies[0].client_id, /^[0-9a-f]{32}$/);
      assert.deepEqual(bodies.map(({ client_id, client_message_id, ...rest }) => rest),
        ['why?', '确认 4820', text].map(text => ({ session: 'one', files: [], request_id: 4294967295, boot_id: 'ui-test', text })));
    } finally {
      await app.close();
    }
  }
});

test('Mobile chat changes views without losing its draft; Enter adds a newline', async () => {
  const app = await setup(390, 'webim');
  try {
    await until(() => app.w.document.querySelector('.chat-input'), 'composer');
    await delay(80);
    const input = app.w.document.querySelector('.chat-input');
    input.value = 'Unsent draft';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    const enter = new app.w.KeyboardEvent('keydown', {
      key: 'Enter',
      bubbles: true,
      cancelable: true,
    });
    input.dispatchEvent(enter);
    assert.equal(enter.defaultPrevented, false);
    app.w.document.querySelector('.shell-header [aria-label="Conversations"]').click();
    await until(() => app.w.document.querySelector('.chat-sessions'), 'conversation list');
    assert.equal(app.w.document.querySelector('.chat-conversation').hidden, true);
    app.w.document.querySelector('[aria-label="Back to conversation"]').click();
    await until(() => !app.w.document.querySelector('.chat-sessions'), 'back to conversation');
    assert.equal(app.w.document.querySelector('.chat-input').value, 'Unsent draft');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Visible viewport changes resize the shared shell without changing zoom', async () => {
  const app = await setup(390);
  try {
    const input = app.w.document.querySelector('.form-field input');
    input.focus();
    app.viewport.height = 420;
    app.viewport.dispatchEvent(new app.w.Event('resize'));
    await until(
      () => app.w.document.documentElement.style.getPropertyValue('--app-height') === '420px',
      'keyboard viewport',
    );
    assert.equal(app.w.document.documentElement.dataset.keyboard, 'true');
    app.viewport.scale = 1.5;
    app.viewport.height = 300;
    app.viewport.dispatchEvent(new app.w.Event('resize'));
    await delay(40);
    assert.equal(app.w.document.documentElement.style.getPropertyValue('--app-height'), '420px');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Desktop Enter keeps its send shortcut without intercepting Shift or IME', async () => {
  const app = await setup(1440, 'webim');
  try {
    const input = app.w.document.querySelector('.chat-input');
    for (const [options, prevented] of [
      [{}, true],
      [{ shiftKey: true }, false],
      [{ isComposing: true }, false],
    ]) {
      const event = new app.w.KeyboardEvent('keydown', {
        key: 'Enter',
        bubbles: true,
        cancelable: true,
        ...options,
      });
      input.dispatchEvent(event);
      assert.equal(event.defaultPrevented, prevented);
    }
    assert.equal(
      app.requests.filter((request) => request.method === 'POST').length,
      0,
      'Empty drafts are never sent',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Saving memory keeps edits made during the request unsaved', async () => {
  const app = await setup(390, 'memory');
  let release;
  try {
    const input = app.w.document.querySelector('textarea[aria-label="User Info"]');
    assert.ok(input);
    const edit = (value) => {
      input.value = value;
      input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    };
    edit('Submitted memory');
    app.holdWrites(
      new Promise((resolve) => {
        release = resolve;
      }),
    );
    const save = () =>
      [...app.w.document.querySelectorAll('.app-footer button')].find(
        (button) => button.textContent === 'Save changes',
      );
    await until(() => save(), 'memory save actions');
    save().click();
    await until(
      () => app.requests.some((request) => request.path === '/api/files/upload'),
      'memory write',
    );
    edit('Still typing');
    release();
    await until(() => save() && !save().disabled, 'new edits remain unsaved');
    const write = app.requests.find((request) => request.path === '/api/files/upload');
    assert.equal(await write.body.text(), 'Submitted memory');
    [...app.w.document.querySelectorAll('.app-footer button')]
      .find((button) => button.textContent === 'Discard')
      .click();
    assert.equal(input.value, 'Submitted memory');
    assert.deepEqual(app.errors, []);
  } finally {
    release?.();
    await app.close();
  }
});

test('Memory page replays the long-term journal and rejects oversized profiles', async () => {
  const app = await setup(390, 'memory');
  try {
    const longTerm = () => app.w.document.querySelector('textarea[aria-label="Long-term Memory"]');
    await until(() => longTerm(), 'long-term memory rendered');
    assert.equal(longTerm().value, '# Global\n- Prefers green tea [preference]');
    assert.ok(longTerm().readOnly);

    const input = app.w.document.querySelector('textarea[aria-label="User Info"]');
    input.value = 'x'.repeat(8193);
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    const save = () =>
      [...app.w.document.querySelectorAll('.app-footer button')].find(
        (button) => button.textContent === 'Save changes',
      );
    await until(() => save(), 'memory save actions');
    save().click();
    await until(
      () => app.w.document.body.textContent.includes('8192-byte limit'),
      'oversized profile rejected',
    );
    assert.ok(!app.requests.some((request) => request.path === '/api/files/upload'));
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Files share lazy directory reads, filter locally and sample disk usage only on refresh', async () => {
  let free = 1024;
  const device = {
    fetch({ path, url, respond }) {
      if (path === '/api/status') return respond({
        boot_id: 'files', automation: {}, disk: { total_bytes: 4096, free_bytes: free },
      });
      if (path !== '/api/files') return;
      const dir = url.searchParams.get('path');
      const entries = dir === '/' ? [{ name: 'apps', path: '/apps', is_dir: true }] : [
        { name: 'trace.log', path: '/apps/trace.log', size: 102400 },
        { name: 'test #1.lua', path: '/apps/test #1.lua', size: 10 },
      ];
      return respond({ path: dir, entries });
    },
  };
  const app = await setup(1440, 'files', undefined, {}, device);
  try {
    const doc = app.w.document;
    const requests = (path) => app.requests.filter((r) => r.path === path);
    assert.equal(requests('/api/files').length, 1);
    assert.match(doc.querySelector('.file-disk').textContent, /3\.0 KiB \/ 4\.0 KiB · 75%/);
    doc.querySelector('.file-tree button[aria-label="apps"]').click();
    await until(() => doc.querySelector('.file-tree button[aria-label="apps"]').disabled, 'expand directory');
    doc.querySelector('.file-entry-name').click();
    await until(() => doc.querySelectorAll('.file-entry-name').length === 2, 'cached directory');
    const download = doc.querySelector('.file-row a[download="test #1.lua"]');
    assert.equal(download.getAttribute('href'), '/files/apps/test%20%231.lua');
    assert.equal(doc.querySelector('.file-row .file-delete'), null);
    doc.querySelector('.file-columns button:last-child').click();
    assert.equal(doc.querySelector('.file-entry-name').title, 'trace.log');
    doc.querySelector('.file-columns button:first-child').click();
    const input = doc.querySelector('.file-tools input[type=search]');
    input.value = 'LOG';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    assert.equal(doc.querySelectorAll('.file-entry-name').length, 1);
    doc.querySelector('.file-entry-name').click();
    assert.match(doc.querySelector('.file-preview').textContent, /trace\.log/);
    assert.ok(!app.requests.some((r) => r.path.startsWith('/files/')));
    input.value = '';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    doc.querySelector('.file-entry-name').click();
    await until(() => doc.querySelector('.file-preview pre')?.textContent === 'Original memory text', 'text preview');
    assert.equal(requests('/files/apps/test%20%231.lua').length, 1);
    assert.equal(requests('/api/files').length, 2);
    free = 4095;
    doc.dispatchEvent(new app.w.Event('visibilitychange'));
    await until(() => requests('/api/status').length >= 2, 'shell status poll');
    await delay(20);
    assert.match(doc.querySelector('.file-disk').textContent, /75%/);
    doc.querySelector('.files [aria-label="Refresh"]').click();
    await until(() => doc.querySelector('.file-disk')?.textContent.includes('<1%'), 'manual disk refresh');
    assert.equal(requests('/api/status').filter((r) => r.search === '?fresh=1').length, 1);
    assert.equal(requests('/api/files').length, 3);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Folder downloads start at zero and cancellation releases the transfer controls', async () => {
  let signal;
  const app = await setup(1440, 'files', undefined, {}, {
    fetch({ path, url, options, respond }) {
      if (path !== '/api/files') return;
      const dir = url.searchParams.get('path');
      if (dir === '/') return respond({ path: dir, entries: [{ name: 'apps', path: '/apps', is_dir: true }] });
      signal = options.signal;
      return new Promise((_, reject) => {
        signal.addEventListener('abort', () => reject(signal.reason), { once: true });
      });
    },
  });
  try {
    const doc = app.w.document;
    const values = [];
    const proto = app.w.HTMLProgressElement.prototype;
    const value = Object.getOwnPropertyDescriptor(proto, 'value');
    Object.defineProperty(proto, 'value', {
      ...value,
      set(next) {
        values.push(next);
        value.set.call(this, next);
      },
    });
    const download = doc.querySelector('.file-row [aria-label="Download folder: apps"]');
    download.click();
    await until(() => signal && doc.querySelector('.files progress'), 'download started');
    assert.ok(download.disabled);
    assert.equal(values[0], 0);
    assert.ok(values.every(Number.isFinite));
    doc.querySelector('.files progress + button').click();
    await until(() => signal.aborted && !doc.querySelector('.files progress'), 'download cancelled');
    assert.ok(!download.disabled);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Changing folders or preview targets cancels stale reads and ignores late responses', async () => {
  const pending = {};
  const device = {
    fetch({ path, url, options, respond }) {
      const dir = url.searchParams.get('path');
      const list = (names) => respond({ path: dir, entries: names.map((name) => ({
        name, path: `${dir === '/' ? '' : dir}/${name}`, is_dir: !name.includes('.'), size: 100,
      })) });
      if (path === '/api/files' && dir === '/') return list(['first', 'second']);
      if (path === '/api/files' && dir === '/second') return list(['old.md', 'new.md']);
      if (dir === '/first' || path === '/files/second/old.md') {
        return new Promise((resolve) => {
          pending[dir ?? path] = {
            signal: options.signal,
            resolve: () => resolve(dir ? list(['stale']) : respond('stale')),
          };
        });
      }
    },
  };
  const app = await setup(1440, 'files', undefined, {}, device);
  try {
    const doc = app.w.document;
    const row = (name) => doc.querySelector(`.file-entry-name[title="${name}"]`);
    row('first').click();
    row('second').click();
    await until(() => row('old.md'), 'second folder');
    assert.ok(pending['/first'].signal.aborted);
    pending['/first'].resolve();
    row('old.md').click();
    row('new.md').click();
    const read = pending['/files/second/old.md'];
    assert.ok(read.signal.aborted);
    read.resolve();
    await until(() => doc.querySelector('.file-preview pre')?.textContent === 'Original memory text', 'current preview');
    assert.ok(row('new.md'));
    assert.ok(!row('stale'));
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Mobile rows expose downloads and require Dev Mode and confirmation for deletion', async () => {
  const app = await setup(390, 'files');
  try {
    const doc = app.w.document;
    const remove = () => doc.querySelector('.file-row [aria-label="Delete: user.md"]');
    const deletes = () => app.requests.filter((r) => r.path === '/api/files' && r.method === 'DELETE');
    assert.ok(doc.querySelector('.file-row a[download="user.md"]'));
    assert.equal(remove(), null);
    doc.querySelector('.file-dev').click();
    app.w.confirm = () => false;
    remove().click();
    assert.equal(deletes().length, 0);
    app.w.confirm = () => true;
    remove().click();
    await until(() => deletes().length && !doc.querySelector('.file-dev').disabled, 'deletion');
    assert.equal(new URLSearchParams(deletes()[0].search).get('path'), '/agent/profile/user.md');
    doc.querySelector('.file-dev').click();
    assert.equal(remove(), null);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('File editor preserves newer text and confirms before discarding it', async () => {
  const app = await setup(390, 'files');
  let release;
  try {
    [...app.w.document.querySelectorAll('button')]
      .find((button) => button.textContent === 'Dev Mode')
      .click();
    app.w.document.querySelector('.file-entry-name').click();
    await until(
      () => app.w.document.querySelector('.file-editor-input')?.value === 'Original memory text',
      'file loaded',
    );
    const input = app.w.document.querySelector('.file-editor-input');
    assert.equal(input.closest('dialog').open, true);
    const edit = (value) => {
      input.value = value;
      input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    };
    edit('Submitted file');
    app.holdWrites(
      new Promise((resolve) => {
        release = resolve;
      }),
    );
    const save = () =>
      [...app.w.document.querySelectorAll('.file-editor-modal .modal-actions button')].find(
        (button) => button.textContent === 'Save',
      );
    save().click();
    await until(
      () => app.requests.some((request) => request.path === '/api/files/upload'),
      'file write',
    );
    edit('Newer file text');
    release();
    await until(() => save() && !save().disabled, 'newer file stays editable');
    assert.equal(input.value, 'Newer file text');
    assert.equal(
      await app.requests.find((request) => request.path === '/api/files/upload').body.text(),
      'Submitted file',
    );
    app.w.confirm = () => false;
    app.w.document.querySelector('.file-editor-modal [aria-label="Close"]').click();
    assert.equal(input.closest('dialog').open, true);
    app.w.confirm = () => true;
    app.w.document.querySelector('.file-editor-modal [aria-label="Close"]').click();
    await until(() => !app.w.document.querySelector('.file-editor-input'), 'editor closed');
    assert.deepEqual(app.errors, []);
  } finally {
    release?.();
    await app.close();
  }
});

test('Single file upload displays progress and blocks concurrent writes', async () => {
  const app = await setup(1440, 'files');
  let release;
  try {
    const { w } = app;
    [...w.document.querySelectorAll('button')]
      .find((button) => button.textContent === 'Dev Mode')
      .click();
    const fileInput = [...w.document.querySelectorAll('input[type="file"]')].find(
      (input) => !input.webkitdirectory,
    );
    assert.ok(fileInput, 'single file input');
    const file = new w.File(['0123456789'], 'demo.bin');
    Object.defineProperty(fileInput, 'files', { value: [file], configurable: true });
    fileInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    app.holdWrites(
      new Promise((resolve) => {
        release = resolve;
      }),
    );
    const uploadBtn = () =>
      [...w.document.querySelectorAll('button')].find((button) => button.textContent === 'Upload');
    uploadBtn().click();
    await until(
      () => w.document.body.textContent.includes('Uploading /demo.bin'),
      'upload progress shown',
    );
    assert.match(w.document.body.textContent, /50%/);
    assert.equal(uploadBtn().disabled, true);
    release();
    await until(
      () => !w.document.body.textContent.includes('Uploading /demo.bin'),
      'upload progress cleared',
    );
    assert.equal(uploadBtn(), undefined);
    await until(() => [...w.document.querySelectorAll('.file-tools button')]
      .some((button) => button.textContent === 'Upload File' && !button.disabled), 'upload picker enabled');
    assert.match(w.document.body.textContent, /Upload completed/);
    assert.deepEqual(app.errors, []);
  } finally {
    release?.();
    await app.close();
  }
});

for (const page of ['llm', 'start']) {
  test(`Model discovery uses unsaved configuration and preserves manual input on ${page}`, async () => {
    const app = await setup(390, page);
    try {
      const { w } = app;
      await until(() => w.document.querySelector('.model-field input'), 'model field');
      const input = w.document.querySelector('.model-field input');
      const button = w.document.querySelector('.model-field .model-fetch-button');
      const edit = (element, value) => {
        element.value = value;
        element.dispatchEvent(new w.Event('input', { bubbles: true }));
      };
      edit(input, 'manual-model');
      const key = [...w.document.querySelectorAll('input')].find(
        (element) => element.type === 'password',
      );
      assert.ok(key, 'API key field');
      edit(key, 'unsaved-key');
      const writesBefore = app.requests.filter(
        (r) => r.path === '/api/config' && r.method === 'POST',
      ).length;
      button.click();
      await until(() => w.document.querySelector('.model-field [role="status"]'), 'models fetched');
      assert.equal(
        w.document.querySelectorAll('.model-field input').length,
        1,
        'one editable field',
      );
      assert.equal(w.document.querySelector('.model-field select'), null);
      input.focus();
      if (page === 'llm') {
        w.document.querySelector('.model-field button[aria-label="Choose a model"]').click();
      } else {
        input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true }));
      }
      await until(
        () => w.document.querySelectorAll('.model-field [role="option"]').length === 2,
        'model suggestions',
      );
      assert.equal(input.value, 'manual-model', 'fetching never overwrites the model');
      assert.deepEqual(
        [...w.document.querySelectorAll('.model-field [role="option"]')].map((o) =>
          o.textContent.trim(),
        ),
        ['model-a', 'model-b'],
      );
      assert.equal(
        JSON.parse(app.requests.find((r) => r.path === '/api/llm/models').body).api_key,
        'unsaved-key',
      );
      assert.ok(
        app.requests.filter((r) => r.path === '/api/config' && r.method === 'POST').length ===
          writesBefore,
        'query does not save',
      );
      w.document.querySelector('.model-field [role="option"]').click();
      assert.equal(input.value, 'model-a', 'clicking a suggestion updates the same field');
      edit(input, '-b');
      await until(
        () => w.document.querySelectorAll('.model-field [role="option"]').length === 1,
        'filtered candidates',
      );
      input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Enter', bubbles: true }));
      assert.equal(input.value, 'model-b', 'Enter selects the filtered candidate');
      edit(input, 'model-a');
      input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
      assert.equal(input.value, 'model-a', 'closing the list preserves manual input');
      assert.equal(input.getAttribute('aria-expanded'), 'false');
      app.modelResponse(() => ({ status: 502, body: { error: 'unsupported' } }));
      button.click();
      await until(
        () => w.document.querySelector('.model-field [role="alert"]'),
        'discovery failure',
      );
      assert.match(
        w.document.querySelector('.model-field [role="alert"]').textContent,
        /does not support/,
      );
      assert.equal(input.value, 'model-a');
      edit(input, 'other-manual-model');
      assert.equal(input.value, 'other-manual-model');
      assert.deepEqual(app.errors, []);
    } finally {
      await app.close();
    }
  });
}

test('Changing discovery credentials clears candidates and ignores an older response', async () => {
  const app = await setup(390, 'llm');
  let release;
  try {
    const { w } = app;
    const button = w.document.querySelector('.model-field .model-fetch-button');
    const key = [...w.document.querySelectorAll('input')].find(
      (element) => element.type === 'password',
    );
    button.click();
    await until(() => w.document.querySelector('.model-field [role="status"]'), 'models fetched');
    const input = w.document.querySelector('.model-field input');
    input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true }));
    await until(
      () => w.document.querySelector('.model-field [role="option"]'),
      'initial suggestions',
    );
    app.modelResponse(
      () =>
        new Promise((resolve) => {
          release = resolve;
        }),
    );
    button.click();
    await until(() => release, 'pending discovery');
    key.value = 'different-key';
    key.dispatchEvent(new w.Event('input', { bubbles: true }));
    assert.equal(w.document.querySelectorAll('.model-field [role="option"]').length, 0);
    release({ models: ['stale-model'], truncated: false });
    await delay(80);
    assert.equal(w.document.querySelectorAll('.model-field [role="option"]').length, 0);
    assert.equal(w.document.querySelector('.model-field [role="status"]'), null);
    app.modelResponse(() => ({ models: [], truncated: false }));
    button.click();
    await until(() => w.document.querySelector('.model-field [role="status"]'), 'empty list');
    assert.match(w.document.querySelector('.model-field [role="status"]').textContent, /No models/);
    assert.deepEqual(app.errors, []);
  } finally {
    release?.({ models: [], truncated: false });
    await app.close();
  }
});

test('Image generation section fetches and selects models through /api/llm/models', async () => {
  const app = await setup(1440, 'llm');
  try {
    const { w } = app;
    const toggle = [...w.document.querySelectorAll('[role="button"]')].find((element) =>
      element.textContent.includes('Image Generation Model'),
    );
    assert.ok(toggle, 'image generation collapsible toggle');
    toggle.click();
    await until(
      () => w.document.querySelectorAll('.model-field').length === 2,
      'image generation ModelField mounted',
    );
    const preset = [...w.document.querySelectorAll('button')].find(
      (button) => button.textContent.trim() === 'DashScope (Wanxiang)',
    );
    assert.ok(preset, 'DashScope preset button');
    preset.click();
    const passwords = [...w.document.querySelectorAll('input[type="password"]')];
    assert.equal(passwords.length, 2, 'LLM and image generation API key fields');
    passwords[1].value = 'img-unsaved-key';
    passwords[1].dispatchEvent(new w.Event('input', { bubbles: true }));
    app.modelResponse(() => ({
      models: ['z-image-turbo', 'wan2.7-image'],
      truncated: false,
    }));
    const imageField = w.document.querySelectorAll('.model-field')[1];
    imageField.querySelector('.model-fetch-button').click();
    await until(() => imageField.querySelector('[role="status"]'), 'image models fetched');
    assert.match(imageField.querySelector('[role="status"]').textContent, /image generation/);
    const request = JSON.parse(app.requests.find((r) => r.path === '/api/llm/models').body);
    assert.equal(request.backend_type, 'dashscope');
    assert.equal(request.base_url, 'https://dashscope.aliyuncs.com/api/v1');
    assert.equal(request.auth_type, 'bearer');
    assert.equal(request.api_key, 'img-unsaved-key');
    imageField.querySelector('button[aria-label="Choose a model"]').click();
    await until(
      () => imageField.querySelectorAll('[role="option"]').length === 2,
      'image model suggestions',
    );
    imageField.querySelectorAll('[role="option"]')[1].click();
    assert.equal(imageField.querySelector('input').value, 'z-image-turbo');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Large file upload chunks by 32 KiB, retries transient failures and cleans up fatal errors', async () => {
  const app = await setup(1440, 'files');
  try {
    const { w } = app;
    [...w.document.querySelectorAll('button')]
      .find((button) => button.textContent === 'Dev Mode')
      .click();
    const fileInput = [...w.document.querySelectorAll('input[type="file"]')].find(
      (input) => !input.webkitdirectory,
    );
    const totalSize = 80 * 1024;
    const bytes = new Uint8Array(totalSize);
    for (let i = 0; i < totalSize; i++) bytes[i] = (i * 13 + 7) & 0xff;
    const file = new w.File([bytes], 'large.bin');

    const receivedChunks = new Map();
    let failedSecondChunkOnce = false;
    app.setUploadHandler(async (url, body) => {
      const offset = Number(url.searchParams.get('offset') ?? '0');
      if (offset === 32768 && !failedSecondChunkOnce) {
        failedSecondChunkOnce = true;
        return { networkError: true };
      }
      receivedChunks.set(offset, new Uint8Array(await body.arrayBuffer()));
      return { status: 200 };
    });

    Object.defineProperty(fileInput, 'files', { value: [file], configurable: true });
    fileInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    const uploadBtn = () =>
      [...w.document.querySelectorAll('button')].find((button) => button.textContent === 'Upload');
    uploadBtn().click();
    await until(
      () => w.document.body.textContent.includes('Upload completed'),
      'chunked upload complete',
    );

    const uploads = app.requests.filter((request) => request.path === '/api/files/upload');
    assert.deepEqual(
      uploads.map((request) => request.search),
      [
        '?path=%2Flarge.bin&offset=0&total=81920',
        '?path=%2Flarge.bin&offset=32768',
        '?path=%2Flarge.bin&offset=32768',
        '?path=%2Flarge.bin&offset=65536',
      ],
    );
    const reassembled = new Uint8Array(totalSize);
    for (const [offset, chunk] of receivedChunks) reassembled.set(chunk, offset);
    assert.deepEqual(reassembled, bytes);

    // Non-retryable 507 on a later chunk stops immediately and deletes partial file.
    app.requests.length = 0;
    app.setUploadHandler(async (url) => {
      const offset = Number(url.searchParams.get('offset') ?? '0');
      if (offset === 32768) {
        return { status: 507, body: { error: 'Insufficient storage space' } };
      }
      return { status: 200 };
    });
    Object.defineProperty(fileInput, 'files', { value: [file], configurable: true });
    fileInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    uploadBtn().click();
    await until(
      () => w.document.body.textContent.includes('Insufficient storage space'),
      'insufficient storage toast shown',
    );
    assert.ok(
      app.requests.some(
        (request) => request.path === '/api/files' && request.method === 'DELETE',
      ),
      'partial upload cleaned up on failure',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('ConnectionOverlay opens only after 3 consecutive status poll failures', async () => {
  const app = await setup(1440, 'status');
  try {
    const { w } = app;
    const refreshBtn = () =>
      [...w.document.querySelectorAll('button')].find(
        (button) => button.textContent === 'Reload Status',
      );
    await until(() => refreshBtn(), 'status page mounted');

    let failStatus = true;
    app.setStatusHandler(async () => {
      if (failStatus) throw new Error('Simulated timeout');
      return null;
    });

    refreshBtn().click();
    await delay(50);
    assert.equal(w.document.querySelector('.connection-dialog'), null, '1st failure stays connected');

    refreshBtn().click();
    await delay(50);
    assert.equal(w.document.querySelector('.connection-dialog'), null, '2nd failure stays connected');

    refreshBtn().click();
    await until(
      () => w.document.querySelector('.connection-dialog'),
      '3rd failure opens ConnectionOverlay',
    );

    failStatus = false;
    w.document.querySelector('.connection-dialog button').click();
    await until(
      () => !w.document.querySelector('.connection-dialog'),
      'successful retry closes ConnectionOverlay',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});
