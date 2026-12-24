import test from 'node:test';
import assert from 'node:assert/strict';
import { setup, until } from './support/appShell.mjs';

test('The language menu supports keyboard navigation, dismissal and selection', async () => {
  const app = await setup(1440);
  try {
    const { w } = app;
    const doc = w.document;
    const trigger = doc.querySelector('[aria-label="More options"][aria-haspopup="menu"]');
    assert.ok(trigger);
    trigger.focus();
    trigger.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true }),
    );
    const menu = () => doc.getElementById(trigger.getAttribute('aria-controls'));
    await until(
      () => menu() && doc.activeElement === menu().querySelector('[role="menuitemradio"]'),
      'menu opens and focuses first item',
    );
    assert.equal(trigger.getAttribute('aria-expanded'), 'true');
    app.viewport.width = 180;
    app.viewport.offsetLeft = 30;
    app.viewport.dispatchEvent(new w.Event('resize'));
    assert.equal(menu().style.maxWidth, '164px');
    assert.equal(menu().style.minWidth, '164px');
    assert.equal(menu().style.left, '38px');
    app.viewport.width = 1440;
    app.viewport.offsetLeft = 0;
    app.viewport.dispatchEvent(new w.Event('resize'));
    const items = [...menu().querySelectorAll('[role="menuitem"], [role="menuitemradio"]')];
    assert.equal(items[0].getAttribute('aria-checked'), 'true');
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'End', bubbles: true, cancelable: true }),
    );
    assert.equal(doc.activeElement, items.at(-1));
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'Home', bubbles: true, cancelable: true }),
    );
    assert.equal(doc.activeElement, items[0]);
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'ArrowUp', bubbles: true, cancelable: true }),
    );
    assert.equal(doc.activeElement, items.at(-1));
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true }),
    );
    assert.equal(doc.activeElement, items[0]);
    let escapedToBody = false;
    const onBodyKey = (event) => {
      if (event.key === 'Escape') escapedToBody = true;
    };
    doc.body.addEventListener('keydown', onBodyKey);
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }),
    );
    doc.body.removeEventListener('keydown', onBodyKey);
    assert.equal(escapedToBody, false, 'Escape stays handled by the menu');
    await until(() => !menu(), 'Escape closes menu');
    assert.equal(doc.activeElement, trigger);
    trigger.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'ArrowUp', bubbles: true, cancelable: true }),
    );
    await until(
      () =>
        menu() &&
        doc.activeElement ===
          menu().querySelectorAll('[role="menuitem"], [role="menuitemradio"]')[items.length - 1],
      'ArrowUp opens at last item',
    );
    doc.activeElement.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Tab', bubbles: true }));
    await until(() => !menu(), 'Tab closes menu');
    assert.equal(doc.activeElement, trigger);
    trigger.click();
    await until(menu, 'menu reopens');
    doc.body.dispatchEvent(new w.PointerEvent('pointerdown', { bubbles: true }));
    await until(() => !menu(), 'outside pointer closes menu');
    trigger.click();
    await until(menu, 'menu opens before scrolling');
    menu().dispatchEvent(new w.Event('scroll'));
    assert.ok(menu(), 'scrolling the menu does not dismiss it');
    w.dispatchEvent(new w.Event('scroll'));
    await until(() => !menu(), 'scrolling outside closes menu');
    trigger.click();
    await until(
      () => menu() && doc.activeElement === menu().querySelector('[role="menuitemradio"]'),
      'menu opens before focus leaves',
    );
    const outside = doc.createElement('button');
    doc.body.appendChild(outside);
    outside.focus();
    await until(() => !menu(), 'moving focus outside closes menu');
    assert.equal(doc.activeElement, outside);
    trigger.click();
    await until(menu, 'menu opens for language selection');
    [...menu().querySelectorAll('[role="menuitemradio"]')]
      .find((item) => item.textContent.includes('简体中文'))
      .click();
    await until(
      () => doc.documentElement.lang === 'zh-CN' && !menu(),
      'language changes and menu closes',
    );
    assert.equal(w.localStorage.getItem('esp-claw-lang'), 'zh-cn');
    trigger.click();
    await until(menu, 'translated menu opens');
    const selected = [...menu().querySelectorAll('[role="menuitemradio"]')].find(
      (item) => item.getAttribute('aria-checked') === 'true',
    );
    assert.match(selected.textContent, /简体中文/);
    const link = [...menu().querySelectorAll('a')].find((item) => item.href.includes('/zh-cn/'));
    assert.ok(link);
    link.addEventListener('click', (event) => event.preventDefault());
    link.click();
    await until(() => !menu(), 'external link closes menu');
    assert.equal(doc.activeElement, trigger);
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});

test('Conversation actions use a portalled keyboard menu and open the rename dialog', async () => {
  const app = await setup(1440, 'webim');
  try {
    const { w } = app;
    const doc = w.document;
    const trigger = () => doc.querySelector('.chat-session [aria-label="Conversation actions"]');
    await until(trigger, 'conversation actions');
    trigger().click();
    const menu = () =>
      doc.querySelector('[role="menu"][aria-label="Conversation actions"]:not([hidden])');
    await until(
      () => menu() && doc.activeElement === menu().querySelector('[role="menuitem"]'),
      'conversation menu opens',
    );
    assert.equal(menu().closest('.chat-session-items'), null, 'menu is outside the scrolling list');
    const items = [...menu().querySelectorAll('[role="menuitem"]')];
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'End', bubbles: true, cancelable: true }),
    );
    assert.equal(doc.activeElement, items.at(-1));
    doc.activeElement.dispatchEvent(
      new w.KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }),
    );
    await until(() => !menu(), 'conversation menu closes');
    assert.equal(doc.activeElement, trigger());
    trigger().click();
    await until(menu, 'conversation menu reopens');
    [...menu().querySelectorAll('[role="menuitem"]')]
      .find((item) => item.textContent.trim() === 'Rename')
      .click();
    await until(() => doc.querySelector('dialog[open] input'), 'rename dialog opens');
    assert.equal(doc.querySelector('dialog[open] input').value, 'First conversation');
    assert.deepEqual(app.errors, []);
  } finally {
    await app.close();
  }
});
