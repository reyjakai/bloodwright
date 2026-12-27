import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, rm, stat } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import { PassThrough } from 'node:stream';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { createMcpServer } from 'bloodwright-core/mcp';
import manifest from 'bloodwright-core/package.json' with { type: 'json' };

const cliPath = fileURLToPath(new URL('../cli.js', import.meta.url));
const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;

function client(input, output) {
  const lines = createInterface({ input: output, terminal: false })[Symbol.asyncIterator]();
  let nextId = 0;
  const send = message => input.write(JSON.stringify({ jsonrpc: '2.0', ...message }) + '\n');
  const notify = method => send({ method });
  const read = async () => {
    const { value, done } = await lines.next();
    assert.equal(done, false, 'MCP stream ended before a response');
    const response = JSON.parse(value);
    for (const message of Array.isArray(response) ? response : [response]) assert.equal(message.jsonrpc, '2.0');
    return response;
  };
  const request = async (method, params) => {
    const id = ++nextId;
    send({ id, method, params });
    const response = await read();
    assert.equal(response.id, id);
    return response;
  };
  const call = async (name, args) => (await request('tools/call', { name, arguments: args })).result;
  return { send, notify, read, request, call };
}

test('negotiates MCP, lists tools, and handles notifications and JSON-RPC errors', { timeout: 5_000 }, async (t) => {
  const input = new PassThrough();
  const output = new PassThrough();
  const server = createMcpServer({ input, output });
  t.after(() => { input.destroy(); output.destroy(); });
  const rpc = client(input, output);
  const initialized = await rpc.request('initialize', { protocolVersion: '2025-03-26' });
  assert.deepEqual(initialized.result, {
    protocolVersion: '2025-03-26',
    capabilities: { tools: {} },
    serverInfo: { name: 'bloodwright', version: manifest.version },
  });
  rpc.notify('notifications/initialized');
  assert.deepEqual((await rpc.request('ping')).result, {});
  assert.equal((await rpc.request('initialize', { protocolVersion: 'future' })).result.protocolVersion, '2024-11-05');

  const { result } = await rpc.request('tools/list');
  assert.deepEqual(result.tools.map(tool => tool.name), [
    'browser_open', 'browser_snapshot', 'browser_click', 'browser_fill', 'browser_type', 'browser_press',
    'browser_hover', 'browser_select', 'browser_text', 'browser_eval', 'browser_screenshot', 'browser_tabs',
    'browser_new_tab', 'browser_switch_tab', 'browser_close_tab', 'browser_back', 'browser_forward',
    'browser_reload', 'browser_wait', 'browser_close',
  ]);
  assert.deepEqual(result.tools[0].inputSchema.required, ['url']);
  assert.deepEqual(result.tools[0].inputSchema.properties.engine.enum, ['auto', 'blood', 'chromium']);
  assert.equal(result.tools.every(tool => tool.inputSchema.type === 'object' && tool.description), true);

  rpc.notify('unknown-notification');
  assert.deepEqual((await rpc.request('unknown')).error, { code: -32601, message: 'Method not found' });
  input.write('{malformed\n');
  assert.deepEqual(await rpc.read(), { jsonrpc: '2.0', id: null, error: { code: -32700, message: 'Parse error' } });
  input.write('null\n');
  assert.deepEqual((await rpc.read()).error, { code: -32600, message: 'Invalid Request' });
  input.write(JSON.stringify([
    { jsonrpc: '2.0', id: 'batch', method: 'ping' },
    { jsonrpc: '2.0', method: 'notifications/initialized' },
  ]) + '\n');
  assert.deepEqual(await rpc.read(), [{ jsonrpc: '2.0', id: 'batch', result: {} }]);

  assert.deepEqual(await rpc.call('browser_click', {}), {
    isError: true, content: [{ type: 'text', text: 'Missing required tool argument: target' }],
  });
  assert.deepEqual(await rpc.call('browser_snapshot'), {
    isError: true, content: [{ type: 'text', text: 'No open session: default' }],
  });
  input.end();
  await server.closed;
});

test('applies configurable defaults, preserves overrides, and closes sessions on input close', { timeout: 5_000 }, async (t) => {
  const input = new PassThrough();
  const output = new PassThrough();
  t.after(() => { input.destroy(); output.destroy(); });
  const calls = [];
  let closed = 0;
  const server = createMcpServer({
    input, output,
    defaults: {
      defaultSession: 'fixture', defaultTimeout: 100, defaultEngine: 'chromium',
      defaultHeadless: false, defaultCdpUrl: 'http://localhost:9222',
    },
    sessionManager: {
      open(options) { calls.push(options); },
      eval() {
        const value = { count: 12345678901234567890n };
        value.self = value;
        return { value };
      },
      screenshot({ path }) { return { path }; },
      closeAll() { closed++; },
    },
  });
  const rpc = client(input, output);
  await rpc.call('browser_open', { url: 'about:blank' });
  await rpc.call('browser_open', {
    url: 'about:blank', session: 'another', timeout: 0, engine: 'auto', headless: true, cdpUrl: 'http://localhost:9223',
  });
  assert.deepEqual(calls, [
    { url: 'about:blank', session: 'fixture', timeout: 100, engine: 'chromium', headless: false, cdpUrl: 'http://localhost:9222' },
    { url: 'about:blank', session: 'another', timeout: 0, engine: 'auto', headless: true, cdpUrl: 'http://localhost:9223' },
  ]);
  const evaluated = await rpc.call('browser_eval', { expression: 'fixture' });
  assert.deepEqual(JSON.parse(evaluated.content[0].text), { value: { count: '12345678901234567890', self: '[Circular]' } });
  assert.deepEqual(await rpc.call('browser_screenshot', { path: 'fixture.png' }),
    { content: [{ type: 'text', text: 'Saved screenshot to fixture.png' }] });
  input.destroy();
  await server.closed;
  await server.close();
  assert.equal(closed, 1);
});

test('runs real Chrome MCP tools over CLI stdio and exits cleanly', {
  skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests',
  timeout: 30_000,
}, async () => {
  const dir = await mkdtemp(join(tmpdir(), 'bw-mcp-'));
  const daemonDir = join(dir, 'daemon');
  const fixture = createServer((_, response) => response
    .writeHead(200, { 'Content-Type': 'text/html' })
    .end(`<!doctype html><title>MCP fixture</title>
      <button onclick="document.querySelector('output').textContent = 'Updated'">Update</button>
      <output>Waiting</output>
      <label>Name <input></label>`));
  let child;
  let exited;
  try {
    await new Promise(resolve => fixture.listen(0, '127.0.0.1', resolve));
    child = spawn(process.execPath, [cliPath, 'mcp', '--engine', 'chromium', '--session', 'fixture', '--timeout', '10000'], {
      env: { ...process.env, BLOODWRIGHT_DAEMON_DIR: daemonDir, BLOODWRIGHT_BROWSER_PATH: executablePath },
      stdio: ['pipe', 'pipe', 'pipe'],
    });
    exited = once(child, 'close');
    let stderr = '';
    child.stderr.on('data', chunk => { stderr += chunk; });
    const rpc = client(child.stdin, child.stdout);
    await rpc.request('initialize', { protocolVersion: '2024-11-05' });
    rpc.notify('notifications/initialized');
    const opened = await rpc.call('browser_open', { url: 'http://127.0.0.1:' + fixture.address().port });
    const { title, session } = JSON.parse(opened.content[0].text);
    assert.equal(title, 'MCP fixture');
    assert.equal(session, 'fixture');

    const snapshot = await rpc.call('browser_snapshot');
    const button = snapshot.content[0].text.match(/button "Update" \[ref=(e\d+)\]/)[1];
    const input = snapshot.content[0].text.match(/textbox "Name" \[ref=(e\d+)\]/)[1];
    assert.equal((await rpc.call('browser_click', { target: '@' + button })).isError, undefined);
    assert.equal((await rpc.call('browser_fill', { target: '@' + input, value: 'Jo' })).isError, undefined);
    const diff = await rpc.call('browser_snapshot', { diff: true });
    assert.match(diff.content[0].text, /\+ .*Updated/);
    assert.match(diff.content[0].text, /\+ .*value="Jo"/);
    assert.equal((await rpc.call('browser_snapshot', { diff: true })).content[0].text, '(no changes)');

    const screenshot = await rpc.call('browser_screenshot');
    assert.equal(screenshot.content[0].type, 'image');
    assert.equal(screenshot.content[0].mimeType, 'image/png');
    assert.deepEqual(Buffer.from(screenshot.content[0].data, 'base64').subarray(0, 8),
      Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]));

    rpc.send({ id: 'wait', method: 'tools/call', params: { name: 'browser_wait', arguments: { target: 60_000 } } });
    assert.deepEqual((await rpc.request('ping')).result, {});
    rpc.send({ id: 'close', method: 'tools/call', params: { name: 'browser_close' } });
    const responses = new Map();
    for (let i = 0; i < 2; i++) {
      const { id, result } = await rpc.read();
      responses.set(id, result);
    }
    assert.equal(responses.get('wait').isError, true);
    assert.equal(JSON.parse(responses.get('close').content[0].text).closed, true);
    child.stdin.end();
    assert.deepEqual(await exited, [0, null], stderr);
    assert.equal(stderr, '');
    await assert.rejects(stat(daemonDir), { code: 'ENOENT' });
  } finally {
    if (child && child.exitCode === null && child.signalCode === null) {
      child.kill();
      await exited;
    }
    fixture.close();
    await rm(dir, { recursive: true, force: true });
  }
});
