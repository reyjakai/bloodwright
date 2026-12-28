import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { test } from 'node:test';
import { SessionManager } from 'bloodwright-core/session';

const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;

test('skips pre-aborted and queued session requests', async () => {
  const manager = new SessionManager();
  const controller = new AbortController();
  const reason = new Error('Request cancelled');
  const first = manager.status();
  const queued = manager.eval({ expression: 'document.title', signal: controller.signal });
  controller.abort(reason);
  await assert.rejects(queued, error => error === reason);
  await assert.rejects(manager.open({ url: 'about:blank', signal: controller.signal }), error => error === reason);
  assert.equal((await first).open, false);
  assert.equal((await manager.status()).open, false);
});

test('uses per-tab refs and snapshots for real browser actions', {
  skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests',
  timeout: 30_000,
}, async (t) => {
  const manager = new SessionManager();
  const server = createServer((_, response) => response
    .writeHead(200, { 'Content-Type': 'text/html' })
    .end(`<!doctype html><title>Session fixture</title>
      <h1>Counter</h1>
      <button onclick="document.querySelector('output').textContent = 'Clicked'"
        onmouseenter="this.dataset.hovered = 'yes'">Add</button>
      <output>Waiting</output>
      <label>Name <input></label>
      <label>Color <select><option value="red">Red</option><option value="blue">Blue</option></select></label>`));
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => server.close());
  t.after(() => manager.closeAll());
  const url = 'http://127.0.0.1:' + server.address().port;
  assert.deepEqual(manager.listSessions(), []);
  assert.equal((await manager.status()).open, false);
  await assert.rejects(manager.snapshot(), /No open session/);
  assert.deepEqual(await manager.open({ url, executablePath, engine: 'chromium', timeout: 10_000 }),
    { session: 'default', url: url + '/', title: 'Session fixture', tabIndex: 0 });

  const initial = await manager.snapshot({ diff: true });
  assert.equal(initial.isDiff, false);
  assert.ok(initial.refsCount >= 4);
  const button = initial.text.match(/button "Add" \[ref=(e\d+)\]/)[1];
  const input = initial.text.match(/textbox "Name" \[ref=(e\d+)\]/)[1];
  const select = initial.text.match(/combobox "Color" \[ref=(e\d+)\]/)[1];
  await assert.rejects(manager.click({ target: '@e999' }), /Unknown ref/);
  await manager.hover({ target: '@' + button });
  assert.deepEqual(await manager.eval({ expression: 'document.querySelector("button").dataset.hovered' }), { value: 'yes' });
  await manager.click({ target: '@' + button });
  await manager.fill({ target: '@' + input, value: 'Ada' });
  await manager.type({ target: input, text: '!' });
  await manager.press({ target: input, key: 'Backspace' });
  assert.equal((await manager.text({ target: button })).text, 'Add');
  assert.deepEqual(await manager.select({ target: select, value: 'blue' }), ['blue']);
  assert.equal((await manager.text({ target: 'output' })).text, 'Clicked');
  await manager.wait({ target: '@' + button, timeout: 1_000 });
  await manager.wait({ target: 'output', timeout: 1_000 });
  await manager.wait({ target: 1 });

  const diff = await manager.snapshot({ diff: true });
  assert.equal(diff.isDiff, true);
  assert.equal(diff.changed, true);
  assert.match(diff.text, /\+ .*Clicked/);
  assert.match(diff.text, /\+ .*value="Ada"/);
  assert.equal((await manager.snapshot({ diff: true })).text, '(no changes)');
  assert.deepEqual(await manager.eval({ expression: 'document.querySelector("input").value' }), { value: 'Ada' });
  assert.match((await manager.screenshot()).base64, /^iVBORw0KGgo/);

  assert.equal((await manager.newTab({ url })).tabIndex, 1);
  assert.deepEqual((await manager.tabs()).tabs.map(tab => tab.active), [false, true]);
  await assert.rejects(manager.click({ target: button }), /Unknown ref/);
  assert.equal((await manager.snapshot({ diff: true })).isDiff, false);
  await manager.switchTab({ index: 0 });
  assert.equal((await manager.snapshot({ diff: true })).text, '(no changes)');
  assert.equal((await manager.closeTab({ index: 1 })).tabIndex, 1);
  await assert.rejects(manager.switchTab({ index: 1 }), /No tab/);
  await manager.open({ url });
  assert.equal((await manager.snapshot({ diff: true })).isDiff, false);
  assert.deepEqual(manager.listSessions(), ['default']);
  assert.equal((await manager.close()).closed, true);
  assert.equal((await manager.close()).closed, false);
});

test('relaunches on explicit browser changes and closes while evaluation is pending', {
  skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests',
  timeout: 30_000,
}, async (t) => {
  const manager = new SessionManager();
  const { promise: evaluating, resolve: markEvaluating } = Promise.withResolvers();
  const server = createServer((request, response) => {
    response.end('fixture');
    if (request.url === '/evaluating') markEvaluating();
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => server.close());
  t.after(() => manager.closeAll());
  const url = 'http://127.0.0.1:' + server.address().port;

  await manager.open({ url, executablePath, engine: 'chromium' });
  await manager.newTab();
  await manager.open({ url, engine: 'chromium' });
  assert.equal((await manager.tabs()).tabs.length, 2);
  await manager.open({ url, executablePath, engine: 'auto' });
  assert.equal((await manager.tabs()).tabs.length, 1);

  const pending = manager.eval({
    expression: 'fetch("/evaluating").then(() => new Promise(() => {}))',
  });
  const rejected = assert.rejects(pending, /closed/i);
  await evaluating;
  const queued = assert.rejects(manager.open({ url }), /Session closed/);
  await manager.closeAll();
  await Promise.all([rejected, queued]);
  assert.equal((await manager.status()).open, false);
});
