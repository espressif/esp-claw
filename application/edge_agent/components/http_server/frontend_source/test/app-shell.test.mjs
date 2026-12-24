import test from 'node:test';
import assert from 'node:assert/strict';
import { setTimeout as delay } from 'node:timers/promises';
import { pageTitles, setup, until } from './support/appShell.mjs';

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
    await delay(0);
    dialog.dispatchEvent(new w.MouseEvent('click', backdrop));
    await delay(20);
    assert.equal(dialog.open, true, 'drag from inside must keep the dialog open');
    dialog.dispatchEvent(new w.PointerEvent('pointerdown', backdrop));
    await delay(0);
    dialog.dispatchEvent(new w.MouseEvent('click', backdrop));
    await until(() => !w.document.querySelector('dialog[open]'), 'backdrop click closes');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Task wizard updates its preview and mode when the draft changes', async () => {
  const app = await setup(1440, 'schedules');
  try {
    const doc = app.w.document;
    const wizard = () =>
      [...doc.querySelectorAll('.page-header button')].find(
        (button) => button.textContent.includes('Quick create') && !button.disabled,
      );
    await until(wizard, 'task wizard available');
    wizard().click();
    await until(
      () => doc.querySelector('dialog[open] input[placeholder="drink_water"]'),
      'task wizard opened',
    );
    const dialog = doc.querySelector('dialog[open]');
    const taskId = dialog.querySelector('input[placeholder="drink_water"]');
    taskId.value = 'nightly_check';
    taskId.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    await until(() => dialog.textContent.includes('nightly_check'), 'task preview updates');
    const modes = dialog.querySelectorAll('[role="radio"]');
    assert.ok(modes.length > 1);
    modes[1].click();
    await until(() => modes[1].getAttribute('aria-checked') === 'true', 'task mode updates');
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
      const button = (name) =>
        [...doc.querySelectorAll('button')].find((item) => item.textContent === name);
      const trial = () => button('Trial (OpenAI + Qwen)');
      await until(() => button('OpenAI'), 'LLM settings loaded');
      assert.equal(!!trial(), supported);
      if (supported) {
        trial().click();
        await delay(0);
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
        await delay(0);
        assert.equal(doc.querySelector('input[type=password]').value, '');
      }
      assert.deepEqual(app.errors, []);
    } finally {
      await app.close();
    }
  }

  // Fresh firmware with static endpoint provider keeps Trial available after applying default OpenAI preset.
  const freshWizard = await setup(390, 'start', undefined, {
    llm_endpoint_provider: 'static',
    llm_api_key: '',
    llm_model: '',
    llm_backend_type: '',
    llm_base_url: '',
  });
  try {
    const doc = freshWizard.w.document;
    const button = (name) =>
      [...doc.querySelectorAll('button')].find((item) => item.textContent === name);
    await until(() => doc.querySelector('.setup-body') && button('OpenAI'), 'fresh wizard loaded');
    assert.ok(button('Trial (OpenAI + Qwen)'), 'Trial button survives initial default preset');
    assert.deepEqual(freshWizard.errors, []);
  } finally {
    await freshWizard.close();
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

test('Basic settings saves the device language independently of the web language', async () => {
  const app = await setup(390);
  try {
    const doc = app.w.document;
    const select = [...doc.querySelectorAll('select')].find((el) => el.querySelector('option[value="zh-cn"]'));
    assert.equal(select.value, 'en');
    select.value = 'zh-cn';
    select.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    const save = () => [...doc.querySelectorAll('button')].find((item) => item.textContent === 'Save Tab');
    await until(() => save() && !save().disabled, 'language selection changed');
    save().click();
    await until(() => app.values.ui_language === 'zh-cn', 'device language saved');
    const write = app.requests.find((r) => r.path === '/api/config' && r.method === 'POST');
    assert.deepEqual(JSON.parse(write.body), { ui_language: 'zh-cn', _revisions: { system_ui: 0 } });
    assert.ok(doc.body.textContent.includes('Device interface language'));
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Web IM hides saved detached tool results and keeps notice anchors', async () => {
  const messages = [
    { seq: 1, role: 'user', text: 'Check the board' },
    { seq: 2, role: 'tool_continuation', text: '[detached:results]\n\n[detached:completed]\ntool: lua_exec\ncall_id: call-1\nresult:\n{"ok":true}' },
    { seq: 3, role: 'assistant', text: 'Board ready' },
  ];
  const app = await setup(1440, 'webim', undefined, {}, {
    fetch({ path, respond }) {
      if (path.endsWith('/messages')) {
        return respond({ messages, notices: [{ id: 1, after: 2, text: 'Connected' }],
          total: messages.length, revision: 1, has_more: false, next_before: 0,
          run_state: 'idle', boot_id: 'ui-test' });
      }
    },
  });
  try {
    const doc = app.w.document;
    await until(() => doc.querySelector('[data-role="assistant"]'), 'saved answer');
    assert.deepEqual([...doc.querySelectorAll('.chat-message')].map(row => [row.dataset.role, row.textContent]), [
      ['user', 'Check the board'],
      ['notice', 'Connected'],
      ['assistant', 'Board ready'],
    ]);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Web IM keeps ordinary drafts and confirms the current operation by text only', async () => {
  for (const text of ['确认 4821', '取消']) {
    const app = await setup(390, 'webim', {
      request_id: 4294967295,
      code: 4821,
      api: 'app.remove',
      arguments: '{"app_id":"weather"}',
    });
    try {
      if (text === '取消') {
        Object.defineProperty(app.w, 'sessionStorage', {
          get() {
            throw new Error('Storage disabled');
          },
        });
      }
      const prompt = () => app.w.document.querySelector('[data-role="approval"]');
      await until(() => prompt()?.textContent.includes('weather'), 'operation prompt');
      assert.ok(prompt().textContent.includes('确认 4821'));
      assert.equal(prompt().querySelector('button'), null);
      const input = app.w.document.querySelector('.chat-input');
      const send = async (value) => {
        input.value = value;
        input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
        await delay(0);
        app.w.document.querySelector('.chat-send').click();
        await delay(0);
      };
      for (const value of ['why?', '确认 4820']) {
        await send(value);
        await until(() => !app.w.document.querySelector('.chat-send').disabled, 'reply rejected');
        assert.equal(input.value, value);
        assert.ok(prompt());
      }
      await send(text);
      await until(() => !prompt(), 'decision accepted');
      const posts = app.requests.filter((r) => r.method === 'POST');
      assert.equal(posts.length, 3);
      assert.ok(posts.every((r) => r.path === '/api/webim/send'));
      const bodies = posts.map((r) => JSON.parse(r.body));
      assert.equal(new Set(bodies.map((b) => b.client_message_id)).size, 3);
      assert.equal(new Set(bodies.map((b) => b.client_id)).size, 1);
      assert.match(bodies[0].client_id, /^[0-9a-f]{32}$/);
      assert.deepEqual(
        bodies.map(({ client_id, client_message_id, ...rest }) => rest),
        ['why?', '确认 4820', text].map((text) => ({
          session: 'one',
          files: [],
          request_id: 4294967295,
          boot_id: 'ui-test',
          text,
        })),
      );
    } finally {
      await app.close();
    }
  }
});

test('A first chat message creates a session and sends the draft', async () => {
  let created = false;
  const session = {
    session: 'new-session', title: 'New conversation', source: 'web', alias: '', chat_id: '',
    activity_order: 1, reply_channel: 'web', can_send: true, run_state: 'idle',
  };
  const device = {
    webSocket: class {
      static OPEN = 1;
      static CLOSING = 2;
      readyState = 1;
      constructor() { queueMicrotask(() => this.onopen?.()); }
      send(value) {
        const request = JSON.parse(value);
        queueMicrotask(() => this.onmessage?.({ data: JSON.stringify({
          type: 'subscribed', session: request.session, boot_id: 'ui-test',
        }) }));
      }
      close() { this.readyState = 3; }
    },
    fetch({ path, options, respond }) {
      if (path === '/api/webim/sessions' && options.method === 'POST') {
        created = true;
        return respond(session);
      }
      if (path === '/api/webim/sessions') {
        return respond({ items: created ? [session] : [], has_more: false, next_cursor: 0, boot_id: 'ui-test' });
      }
      if (path === '/api/webim/sessions/new-session/messages') {
        return respond({ messages: [], notices: [], total: 0, revision: 1, has_more: false,
          next_before: 0, run_state: 'idle', boot_id: 'ui-test' });
      }
    },
  };
  const app = await setup(1440, 'webim', undefined, {}, device);
  try {
    await until(() => app.w.document.querySelector('.chat-input'), 'chat composer');
    const input = app.w.document.querySelector('.chat-input');
    input.value = 'First message';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    await delay(0);
    app.w.document.querySelector('.chat-send').click();
    await until(() => app.requests.some((r) => r.path === '/api/webim/send'), 'first message sent');
    const request = app.requests.find((r) => r.path === '/api/webim/send');
    assert.equal(JSON.parse(request.body).session, 'new-session');
    assert.equal(JSON.parse(request.body).text, 'First message');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Chat source selection requests the selected source', async () => {
  const app = await setup(1440, 'webim');
  try {
    await until(() => app.w.document.querySelector('.chat-source-filter select'), 'source filter');
    const filter = app.w.document.querySelector('.chat-source-filter select');
    filter.value = 'telegram';
    filter.dispatchEvent(new app.w.Event('change', { bubbles: true }));
    await until(
      () =>
        app.requests.some(
          (request) =>
            request.path === '/api/webim/sessions' &&
            new URLSearchParams(request.search).get('source') === 'telegram',
        ),
      'filtered session request',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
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
    await delay(0);
    const enter = new app.w.KeyboardEvent('keydown', {
      key: 'Enter',
      bubbles: true,
      cancelable: true,
    });
    input.dispatchEvent(enter);
    await delay(0);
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
      await delay(0);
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
    await delay(0);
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
    await delay(0);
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
      if (path === '/api/status')
        return respond({
          boot_id: 'files',
          automation: {},
          disk: { total_bytes: 4096, free_bytes: free },
        });
      if (path !== '/api/files') return;
      const dir = url.searchParams.get('path');
      const entries =
        dir === '/'
          ? [{ name: 'apps', path: '/apps', is_dir: true }]
          : [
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
    await until(
      () => doc.querySelector('.file-tree button[aria-label="apps"]').disabled,
      'expand directory',
    );
    doc.querySelector('.file-entry-name').click();
    await until(() => doc.querySelectorAll('.file-entry-name').length === 2, 'cached directory');
    const download = doc.querySelector('.file-row a[download="test #1.lua"]');
    assert.equal(download.getAttribute('href'), '/files/apps/test%20%231.lua');
    assert.equal(doc.querySelector('.file-row .file-delete'), null);
    doc.querySelector('.file-columns button:last-child').click();
    await delay(0);
    assert.equal(doc.querySelector('.file-entry-name').title, 'trace.log');
    doc.querySelector('.file-columns button:first-child').click();
    await delay(0);
    const input = doc.querySelector('.file-tools input[type=search]');
    input.value = 'LOG';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    await delay(0);
    assert.equal(doc.querySelectorAll('.file-entry-name').length, 1);
    doc.querySelector('.file-entry-name').click();
    await delay(0);
    assert.match(doc.querySelector('.file-preview').textContent, /trace\.log/);
    assert.ok(!app.requests.some((r) => r.path.startsWith('/files/')));
    input.value = '';
    input.dispatchEvent(new app.w.Event('input', { bubbles: true }));
    await delay(0);
    doc.querySelector('.file-entry-name').click();
    await until(
      () => doc.querySelector('.file-preview pre')?.textContent === 'Original memory text',
      'text preview',
    );
    assert.equal(requests('/files/apps/test%20%231.lua').length, 1);
    assert.equal(requests('/api/files').length, 2);
    free = 4095;
    doc.dispatchEvent(new app.w.Event('visibilitychange'));
    await until(() => requests('/api/status').length >= 2, 'shell status poll');
    await delay(20);
    assert.match(doc.querySelector('.file-disk').textContent, /75%/);
    doc.querySelector('.files [aria-label="Refresh"]').click();
    await until(
      () => doc.querySelector('.file-disk')?.textContent.includes('<1%'),
      'manual disk refresh',
    );
    assert.equal(requests('/api/status').filter((r) => r.search === '?fresh=1').length, 1);
    assert.equal(requests('/api/files').length, 3);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Folder downloads start at zero and cancellation releases the transfer controls', async () => {
  let signal;
  const app = await setup(
    1440,
    'files',
    undefined,
    {},
    {
      fetch({ path, url, options, respond }) {
        if (path !== '/api/files') return;
        const dir = url.searchParams.get('path');
        if (dir === '/')
          return respond({ path: dir, entries: [{ name: 'apps', path: '/apps', is_dir: true }] });
        signal = options.signal;
        return new Promise((_, reject) => {
          signal.addEventListener('abort', () => reject(signal.reason), { once: true });
        });
      },
    },
  );
  try {
    const doc = app.w.document;
    const download = doc.querySelector('.file-row [aria-label="Download folder: apps"]');
    download.click();
    await until(() => signal && doc.querySelector('.files progress'), 'download started');
    assert.ok(download.disabled);
    assert.equal(doc.querySelector('.files progress').value, 0);
    doc.querySelector('.files progress + button').click();
    await until(
      () => signal.aborted && !doc.querySelector('.files progress'),
      'download cancelled',
    );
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
      const list = (names) =>
        respond({
          path: dir,
          entries: names.map((name) => ({
            name,
            path: `${dir === '/' ? '' : dir}/${name}`,
            is_dir: !name.includes('.'),
            size: 100,
          })),
        });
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
    await delay(0);
    row('second').click();
    await until(() => row('old.md'), 'second folder');
    assert.ok(pending['/first'].signal.aborted);
    pending['/first'].resolve();
    row('old.md').click();
    await delay(0);
    row('new.md').click();
    await delay(0);
    const read = pending['/files/second/old.md'];
    assert.ok(read.signal.aborted);
    read.resolve();
    await until(
      () => doc.querySelector('.file-preview pre')?.textContent === 'Original memory text',
      'current preview',
    );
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
    const deletes = () =>
      app.requests.filter((r) => r.path === '/api/files' && r.method === 'DELETE');
    assert.ok(doc.querySelector('.file-row a[download="user.md"]'));
    assert.equal(remove(), null);
    doc.querySelector('.file-dev').click();
    await delay(0);
    app.w.confirm = () => false;
    remove().click();
    await delay(0);
    assert.equal(deletes().length, 0);
    app.w.confirm = () => true;
    remove().click();
    await delay(0);
    await until(() => deletes().length && !doc.querySelector('.file-dev').disabled, 'deletion');
    assert.equal(new URLSearchParams(deletes()[0].search).get('path'), '/agent/profile/user.md');
    doc.querySelector('.file-dev').click();
    await delay(0);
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
    await delay(0);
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
    await delay(0);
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
    await delay(0);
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
    await delay(0);
    const fileInput = [...w.document.querySelectorAll('input[type="file"]')].find(
      (input) => !input.webkitdirectory,
    );
    assert.ok(fileInput, 'single file input');
    const file = new w.File(['0123456789'], 'demo.bin');
    Object.defineProperty(fileInput, 'files', { value: [file], configurable: true });
    fileInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    await delay(0);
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
    await until(
      () =>
        [...w.document.querySelectorAll('.file-tools button')].some(
          (button) => button.textContent === 'Upload File' && !button.disabled,
        ),
      'upload picker enabled',
    );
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
      await delay(0);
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
        await delay(0);
      } else {
        input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true }));
        await delay(0);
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
      await delay(0);
      assert.equal(input.value, 'model-a', 'clicking a suggestion updates the same field');
      edit(input, '-b');
      await until(
        () => w.document.querySelectorAll('.model-field [role="option"]').length === 1,
        'filtered candidates',
      );
      input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Enter', bubbles: true }));
      await delay(0);
      assert.equal(input.value, 'model-b', 'Enter selects the filtered candidate');
      edit(input, 'model-a');
      await delay(0);
      input.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
      await delay(0);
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
    await delay(0);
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
    await delay(0);
    const passwords = [...w.document.querySelectorAll('input[type="password"]')];
    assert.equal(passwords.length, 2, 'LLM and image generation API key fields');
    passwords[1].value = 'img-unsaved-key';
    passwords[1].dispatchEvent(new w.Event('input', { bubbles: true }));
    await delay(0);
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
    await delay(0);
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
    await delay(0);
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
    await delay(0);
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
    await delay(0);
    uploadBtn().click();
    await until(
      () => w.document.body.textContent.includes('Insufficient storage space'),
      'insufficient storage toast shown',
    );
    assert.ok(
      app.requests.some((request) => request.path === '/api/files' && request.method === 'DELETE'),
      'partial upload cleaned up on failure',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Basic settings resumes a pending Wi-Fi configuration on a new page and tolerates a lost poll', async () => {
  let polls = 0;
  const device = {
    fetch({ path, url, respond, metadata, values }) {
      if (path === '/api/config') {
        const meta = metadata();
        if (polls < 2) {
          meta.pending_operation_id = 31;
          meta.providers.find(item => item.id === 'wifi').state = 'applying';
        }
        return respond({ ...values, wifi_ssid: polls < 2 ? '' : 'enrolled', _meta: meta });
      }
      if (path === '/api/config/operations') {
        assert.equal(url.searchParams.get('operation_id'), '31');
        if (++polls === 1) throw new TypeError('channel changed');
        return respond({ operation_id: 31, ok: true, done: true, _meta: metadata() });
      }
    },
  };
  const app = await setup(390, 'basic', undefined, {}, device);
  try {
    const doc = app.w.document;
    assert.match(doc.body.textContent, /Connecting to Wi-Fi/);
    await until(() => doc.querySelector('.form-field input')?.value === 'enrolled', 'refreshed SSID');
    assert.equal(polls, 2);
    assert.equal(app.requests.some(r => r.method === 'POST'), false);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Password-only Wi-Fi change recovers cleanly after a lost POST response', async () => {
  let writes = 0;
  let lostRead = false;
  const device = {
    fetch({ path, options, respond, metadata, values }) {
      if (path === '/api/status') {
        return respond({ boot_id: 'ui-test', wifi_connected: writes === 1, sta_ssid: 'home',
          ip: '10.0.0.5', sta_error: writes === 0 ? 'ESP_ERR_WIFI_PASSWORD' : '', ap_active: true, automation: {} });
      }
      if (path !== '/api/config') return;
      if (options.method === 'POST') {
        const patch = JSON.parse(options.body);
        ++writes;
        values.wifi_password = patch.wifi_password ? '********' : '';
        throw new TypeError('channel changed after commit');
      }
      if (writes === 1 && !lostRead) {
        lostRead = true;
        throw new app.w.TypeError('still reconnecting');
      }
      const meta = metadata();
      meta.providers.find(item => item.id === 'wifi').revision = writes;
      return respond({ ...values, wifi_ssid: 'home', _meta: meta });
    },
  };
  const app = await setup(390, 'basic', undefined, { wifi_ssid: 'home', wifi_password: '********' }, device);
  try {
    const doc = app.w.document;
    const fields = doc.querySelectorAll('.form-field input');
    fields[1].value = 'new-password';
    fields[1].dispatchEvent(new app.w.Event('input', { bubbles: true }));
    const save = () => [...doc.querySelectorAll('button')].find(button => button.textContent === 'Save Tab');
    await until(() => save() && !save().disabled, 'save button ready');
    save().click();
    await until(() => doc.body.textContent.includes('Connected to home at 10.0.0.5'), 'recovered success');
    assert.equal(writes, 1);
    assert.doesNotMatch(doc.body.textContent, /unconfirmed/);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Pending non-Wi-Fi operation does not show Connecting to Wi-Fi', async () => {
  let polls = 0;
  const device = {
    fetch({ path, respond, metadata, values }) {
      if (path === '/api/status') {
        return respond({ boot_id: 'ui-test', wifi_connected: false, sta_ssid: '', ap_active: true, automation: {} });
      }
      if (path === '/api/config') {
        const meta = metadata();
        if (polls < 1) {
          meta.pending_operation_id = 12;
          meta.providers.find(item => item.id === 'time').state = 'applying';
        }
        return respond({ ...values, _meta: meta });
      }
      if (path === '/api/config/operations') {
        ++polls;
        return respond({ operation_id: 12, ok: true, done: true, _meta: metadata() });
      }
    },
  };
  const app = await setup(390, 'basic', undefined, {}, device);
  try {
    const doc = app.w.document;
    assert.doesNotMatch(doc.body.textContent, /Connecting to Wi-Fi/);
    await until(() => polls === 1, 'time op polled');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Basic settings shows live Wi-Fi failure separately from a failed config change', async () => {
  const device = {
    fetch({ path, respond, metadata, values }) {
      if (path === '/api/status') {
        return respond({ boot_id: 'ui-test', wifi_connected: true, sta_ssid: 'original',
          ip: '10.0.0.5', ap_active: true, automation: {} });
      }
      if (path === '/api/config') {
        const meta = metadata();
        Object.assign(meta.providers.find(item => item.id === 'wifi'), {
          state: 'failed', revision: 2, active_revision: 2, error: 'ESP_ERR_WIFI_PASSWORD',
        });
        return respond({ ...values, wifi_ssid: 'original', _meta: meta });
      }
    },
  };
  const app = await setup(390, 'basic', undefined, {}, device);
  try {
    const text = app.w.document.body.textContent;
    assert.match(text, /Connected to original at 10.0.0.5/);
    assert.match(text, /The last Wi-Fi change failed. Wi-Fi authentication failed/);
    assert.doesNotMatch(text, /will retry/);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Basic settings reports live STA errors and clears them once connected', async () => {
  let connected = false;
  const device = {
    fetch({ path, respond, metadata, values }) {
      if (path === '/api/status') {
        return respond({ boot_id: 'ui-test', wifi_connected: connected, sta_ssid: 'home',
          ip: '10.0.0.5', sta_error: connected ? '' : 'ESP_ERR_TIMEOUT', ap_active: true, automation: {} });
      }
      if (path === '/api/config') {
        return respond({ ...values, wifi_ssid: 'home', _meta: metadata() });
      }
    },
  };
  const app = await setup(390, 'basic', undefined, {}, device);
  try {
    const doc = app.w.document;
    assert.match(doc.body.textContent, /Connection timed out/);
    assert.match(doc.body.textContent, /will retry/);
    connected = true;
    doc.dispatchEvent(new app.w.Event('visibilitychange'));
    await until(() => doc.body.textContent.includes('Connected to home at 10.0.0.5'), 'late connection');
    assert.doesNotMatch(doc.body.textContent, /Connection timed out/);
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
    assert.equal(
      w.document.querySelector('.connection-dialog'),
      null,
      '1st failure stays connected',
    );

    refreshBtn().click();
    await delay(50);
    assert.equal(
      w.document.querySelector('.connection-dialog'),
      null,
      '2nd failure stays connected',
    );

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

test('Deleting WeChat credentials on IM page clears its configuration', async () => {
  const app = await setup(1440, 'im', undefined, {
    wechat_token: 'wx-secret-token',
    wechat_account_id: 'wx-account',
  });
  try {
    const doc = app.w.document;
    const clearButton = () =>
      [...doc.querySelectorAll('button')].find(
        (button) => button.textContent.trim() === 'Clear Config',
      );
    await until(clearButton, 'WeChat clear action available');
    clearButton().click();
    const save = () =>
      [...doc.querySelectorAll('button')].find(
        (button) => button.textContent.includes('Save Tab') && !button.disabled,
      );
    await until(save, 'clearing WeChat marks tab dirty');
    save().click();
    await until(() => app.values.wechat_token === '', 'WeChat token cleared');
    assert.equal(app.values.wechat_account_id, '');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Deleting the active top Web IM conversation selects the next remaining session', async () => {
  const sessions = [
    {
      session: 'one',
      title: 'First conversation',
      source: 'web',
      alias: '',
      chat_id: '',
      activity_order: 2,
      reply_channel: 'web',
      can_send: true,
      run_state: 'idle',
    },
    {
      session: 'two',
      title: 'Second conversation',
      source: 'web',
      alias: '',
      chat_id: '',
      activity_order: 1,
      reply_channel: 'web',
      can_send: true,
      run_state: 'idle',
    },
  ];
  let deleted = false;
  const app = await setup(1440, 'webim', undefined, {}, {
    fetch({ path, options, respond }) {
      if (path === '/api/webim/sessions') {
        return respond({
          items: deleted ? sessions.slice(1) : sessions,
          has_more: false,
          next_cursor: 0,
          boot_id: 'ui-test',
        });
      }
      if (path === '/api/webim/sessions/one' && options.method === 'DELETE') {
        deleted = true;
        return respond({ ok: true });
      }
      if (path === '/api/webim/sessions/two/messages') {
        return respond({
          messages: [{ seq: 1, role: 'assistant', text: 'Second thread' }],
          total: 1,
          revision: 1,
          has_more: false,
          next_before: 0,
          run_state: 'idle',
          boot_id: 'ui-test',
        });
      }
    },
  });
  try {
    const doc = app.w.document;
    await until(
      () => doc.querySelectorAll('.chat-session').length === 2,
      'both conversations listed',
    );
    const loadsBeforeDelete = app.requests.filter(
      (request) => request.path === '/api/webim/sessions/one/messages',
    ).length;
    doc.querySelector('.chat-session [aria-label="Conversation actions"]').click();
    await until(
      () => doc.querySelector('[role="menu"][aria-label="Conversation actions"]'),
      'actions menu opened',
    );
    [...doc.querySelectorAll('[role="menuitem"]')]
      .find((item) => item.textContent.trim() === 'Delete conversation')
      .click();
    await until(() => doc.querySelector('dialog[open]'), 'delete confirmation opened');
    [...doc.querySelectorAll('dialog[open] button')]
      .find((button) => button.textContent.trim() === 'Delete conversation')
      .click();
    await until(
      () => doc.body.textContent.includes('Second thread'),
      'switched to remaining conversation',
    );
    assert.equal(
      app.requests.filter((request) => request.path === '/api/webim/sessions/one/messages').length,
      loadsBeforeDelete,
      'deleted session must not be re-selected or reloaded',
    );
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});
