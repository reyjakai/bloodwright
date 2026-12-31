import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { mkdir, mkdtemp, readdir, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { describe, it } from 'node:test';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { promisify } from 'node:util';
import { launchBrowser } from '../launcher.js';

const execFileAsync = promisify(execFile);
const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(here, '..', '..', '..');
const nativeBin = process.platform === 'win32'
  ? join(repoRoot, 'driver', 'bloodwright.exe')
  : join(repoRoot, 'driver', 'bloodwright');

const PNG_SIG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

function assertActionOk(res) {
  assert.equal(res.isError, undefined, res.content?.[0]?.text);
  const parsed = JSON.parse(res.content[0].text);
  assert.equal(parsed.ok, true);
  assert.equal(typeof parsed.url, 'string');
  return parsed;
}

function parseSnap(res) {
  assert.equal(res.isError, undefined, res.content?.[0]?.text);
  const parsed = JSON.parse(res.content[0].text);
  assert.equal(typeof parsed.url, 'string');
  assert.equal(typeof parsed.title, 'string');
  assert.equal(typeof parsed.snapshot, 'string');
  assert.equal(typeof parsed.snapshotIsDiff, 'boolean');
  assert.equal(typeof parsed.snapshotChanged, 'boolean');
  assert.equal(typeof parsed.interactive, 'boolean');
  assert.equal(typeof parsed.refsCount, 'number');
  return parsed;
}

function startMcp(env = {}, extraArgs = []) {
  const child = spawn(nativeBin, ['mcp', ...extraArgs], {
    stdio: ['pipe', 'pipe', 'pipe'],
    env: { ...process.env, ...env },
  });
  let buf = '';
  const waiters = [];
  const queue = [];
  let stderr = '';

  child.stderr.setEncoding('utf8');
  child.stderr.on('data', d => { stderr += d; });
  child.stdout.setEncoding('utf8');
  child.stdout.on('data', chunk => {
    buf += chunk;
    let nl;
    while ((nl = buf.indexOf('\n')) !== -1) {
      const line = buf.slice(0, nl);
      buf = buf.slice(nl + 1);
      const parsed = JSON.parse(line);
      if (waiters.length) waiters.shift()(parsed);
      else queue.push(parsed);
    }
  });

  function nextMsg(timeoutMs = 20000) {
    if (queue.length) return Promise.resolve(queue.shift());
    return new Promise((res, rej) => {
      const t = setTimeout(() => rej(new Error('MCP response timeout; stderr=' + stderr)), timeoutMs);
      waiters.push(msg => { clearTimeout(t); res(msg); });
    });
  }

  let nextId = 1;
  async function rpc(method, params) {
    const id = nextId++;
    child.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n');
    const resp = await nextMsg();
    assert.equal(resp.id, id);
    return resp;
  }

  async function callTool(name, args = {}) {
    const resp = await rpc('tools/call', { name, arguments: args });
    assert.equal(resp.error, undefined, 'Unexpected JSON-RPC error: ' + JSON.stringify(resp.error));
    return resp.result;
  }

  async function stop() {
    child.stdin.end();
    await new Promise(res => child.once('exit', res));
  }

  return { child, rpc, callTool, nextMsg, stop, rawWrite: s => child.stdin.write(s) };
}

async function startFixtureServer() {
  const srv = createServer((req, res) => {
    const u = new URL(req.url, 'http://127.0.0.1');
    if (u.pathname === '/slow-img.png') {
      // 1x1 valid PNG delayed by 550ms to verify strict waitUntil: 'load' vs 'domcontentloaded'
      const px = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=', 'base64');
      setTimeout(() => {
        res.writeHead(200, { 'content-type': 'image/png', 'cache-control': 'no-store' });
        res.end(px);
      }, 550);
      return;
    }
    if (u.pathname === '/slow-page') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>Slow Page</title></head>
        <body><h1>Slow Asset</h1><img id="slow" src="/slow-img.png?t=${Date.now()}"></body></html>`);
      return;
    }
    if (u.pathname === '/page2') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>Page Two</title></head>
        <body><h1>Second Page</h1><p id="p2">Arrived on page 2</p></body></html>`);
      return;
    }
    if (u.pathname === '/tall') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>Tall</title></head>
        <body style="margin:0"><div style="height:2100px;background:linear-gradient(#222,#800)">Tall</div></body></html>`);
      return;
    }
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
    res.end(`<!doctype html>
      <html><head><title>Parity Fixture</title>
      <style>
        #obscured-wrap { position: relative; width: 120px; height: 40px; }
        #obscured-btn { position: absolute; inset: 0; }
        #cover { position: absolute; inset: 0; background: rgba(0,0,0,0.5); z-index: 10; }
      </style></head>
      <body>
        <h1>Parity Fixture</h1>
        <input id="name" type="text" aria-label="Full Name" value="old">
        <input id="typer" type="text" aria-label="Typer">
        <div id="cedit" contenteditable="true">edit me</div>
        <select id="plan">
          <option value="free">Free</option>
          <option value="pro">Pro</option>
          <option value="legacy" disabled>Legacy</option>
        </select>
        <div id="panel">
          <button id="go-btn" onclick="document.getElementById('out').textContent='clicked:' + document.getElementById('name').value + ':' + document.getElementById('plan').value">Submit Order</button>
          <button id="save-btn" onclick="document.getElementById('out').textContent='saved'">Save Draft</button>
          <button id="hover-btn" onmouseenter="document.getElementById('out').textContent='hovered'">Hover Me</button>
          <button id="dialog-btn" onclick="alert('hi'); document.getElementById('out').textContent='after-alert'">Alert</button>
          <button id="delay-btn" onclick="setTimeout(()=>{ const d=document.createElement('div'); d.id='late'; d.textContent='Appeared!'; document.body.appendChild(d); }, 140)">Reveal Later</button>
        </div>
        <div id="obscured-wrap"><button id="obscured-btn">Blocked</button><div id="cover"></div></div>
        <p class="dup">One</p><p class="dup">Two</p>
        <div id="out">initial</div>
        <a id="nav2" href="/page2">Go Page 2</a>
        <script>
          window.__keys = [];
          document.getElementById('typer').addEventListener('keydown', e => {
            window.__keys.push({ key: e.key, code: e.code, shift: e.shiftKey, ctrl: e.ctrlKey });
          });
        </script>
      </body></html>`);
  });
  await new Promise(r => srv.listen(0, '127.0.0.1', r));
  const addr = srv.address();
  return { url: `http://127.0.0.1:${addr.port}`, close: () => new Promise(r => srv.close(r)) };
}

describe('Native Bloodwright Binary — Full Parity & Security', () => {
  it('enforces MCP JSON-RPC 2.0 protocol, schemas, batch limits, 1 MiB cap, URL allowlist & path containment', async () => {
    const outDir = await mkdtemp(join(tmpdir(), 'bw-mcp-out-'));
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir });
    try {
      const init = await mcp.rpc('initialize', { protocolVersion: '2025-03-26' });
      assert.equal(init.result.protocolVersion, '2025-03-26');
      assert.equal(init.result.serverInfo.name, 'bloodwright');

      const listed = await mcp.rpc('tools/list', {});
      assert.equal(listed.result.tools.length, 27);
      const openTool = listed.result.tools.find(t => t.name === 'browser_open');
      assert.deepEqual(openTool.inputSchema.properties.waitUntil.enum, ['load', 'domcontentloaded', 'commit']);
      assert.equal(openTool.inputSchema.additionalProperties, false);

      // Parse error & invalid request & unknown method
      mcp.rawWrite('{not json\n');
      assert.equal((await mcp.nextMsg()).error.code, -32700);
      mcp.rawWrite('{"jsonrpc":"1.0","id":1,"method":"ping"}\n');
      assert.equal((await mcp.nextMsg()).error.code, -32600);
      const unk = await mcp.rpc('no/such/method', {});
      assert.equal(unk.error.code, -32601);

      // Batching (including notification omission, empty batch, >32 batch)
      mcp.rawWrite(JSON.stringify([
        { jsonrpc: '2.0', id: 'b1', method: 'ping' },
        { jsonrpc: '2.0', method: 'notifications/initialized' },
        { jsonrpc: '2.0', id: 'b2', method: 'ping' },
      ]) + '\n');
      const batchRes = await mcp.nextMsg();
      assert.equal(batchRes.length, 2);
      assert.equal(batchRes[0].id, 'b1');
      assert.equal(batchRes[1].id, 'b2');

      mcp.rawWrite('[]\n');
      assert.equal((await mcp.nextMsg()).error.code, -32600);

      const bigBatch = Array.from({ length: 33 }, (_, i) => ({ jsonrpc: '2.0', id: i, method: 'ping' }));
      mcp.rawWrite(JSON.stringify(bigBatch) + '\n');
      const bigRes = await mcp.nextMsg();
      assert.equal(bigRes.error.code, -32600);
      assert.match(bigRes.error.message, /Batch exceeds 32/);

      // 1 MiB line cap + recovery
      mcp.rawWrite('{"x":"' + 'a'.repeat(1_050_000) + '"}\n');
      const overRes = await mcp.nextMsg();
      assert.equal(overRes.error.code, -32600);
      assert.match(overRes.error.message, /exceeds 1 MiB/);
      const pingAfter = await mcp.rpc('ping', {});
      assert.deepEqual(pingAfter.result, {});

      // URL scheme allowlist
      for (const bad of ['file:///etc/passwd', 'javascript:alert(1)', 'data:text/html,hi', 'chrome://version']) {
        const r = await mcp.callTool('browser_open', { url: bad });
        assert.equal(r.isError, true, `Should block ${bad}`);
        assert.match(r.content[0].text, /not allowed/i);
      }

      // Argument validation
      const extraArg = await mcp.callTool('browser_click', { target: '#a', bogus: 1 });
      assert.equal(extraArg.isError, true);
      assert.match(extraArg.content[0].text, /Invalid tool argument: bogus/);

      // Screenshot path containment
      for (const badPath of ['../escape.png', join(tmpdir(), 'outside.png'), '.']) {
        const r = await mcp.callTool('browser_screenshot', { path: badPath });
        assert.equal(r.isError, true, `Should block path ${badPath}`);
        assert.match(r.content[0].text, /MCP output directory/);
      }
      if (process.platform === 'win32') {
        const r = await mcp.callTool('browser_screenshot', { path: 'CON.png' });
        assert.equal(r.isError, true);
      }
    } finally {
      await mcp.stop();
      await rm(outDir, { recursive: true, force: true });
    }
  });

  it('passes full 20-tool Playwright parity suite over native MCP', async () => {
    const srv = await startFixtureServer();
    const outDir = await mkdtemp(join(tmpdir(), 'bw-mcp-live-'));
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--timeout', '1500']);
    try {
      await mcp.rpc('initialize', { protocolVersion: '2024-11-05' });

      // 1. Strict waitUntil: 'load' waits for 550ms slow image; 'domcontentloaded' does not
      const t0 = performance.now();
      const loadOpen = await mcp.callTool('browser_open', { url: srv.url + '/slow-page' });
      const loadMs = performance.now() - t0;
      assert.equal(loadOpen.isError, undefined, loadOpen.content[0].text);
      const imgDone = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("slow").complete' })).content[0].text);
      assert.equal(imgDone.value, true, 'Default waitUntil=load must wait for slow <img>');
      assert.ok(loadMs >= 450, `Default load finished too early (${loadMs.toFixed(0)}ms)`);

      const t1 = performance.now();
      await mcp.callTool('browser_open', { url: srv.url + '/slow-page', waitUntil: 'domcontentloaded' });
      const dclMs = performance.now() - t1;
      assert.ok(dclMs < 480, `Explicit domcontentloaded waited for slow <img> (${dclMs.toFixed(0)}ms)`);

      // 2. Open main fixture + snapshot + diff
      const openRes = await mcp.callTool('browser_open', { url: srv.url + '/' });
      assert.equal(JSON.parse(openRes.content[0].text).title, 'Parity Fixture');

      const snap1 = parseSnap(await mcp.callTool('browser_snapshot', {}));
      assert.equal(snap1.snapshotIsDiff, false);
      assert.match(snap1.snapshot, /RootWebArea "Parity Fixture"/);
      assert.match(snap1.snapshot, /button "Submit Order" \[ref=e\d+\]/);

      const diffSame = parseSnap(await mcp.callTool('browser_snapshot', { diff: true }));
      assert.equal(diffSame.snapshotIsDiff, true);
      assert.equal(diffSame.snapshotChanged, false);
      assert.equal(diffSame.snapshot, '(no changes)');

      // 3. Fill via @ref, select via CSS, reject disabled option, click via Playwright selectors
      const nameRef = snap1.snapshot.match(/textbox "Full Name"[^\n]*\[ref=(e\d+)\]/)?.[1];
      assert.ok(nameRef, 'Full Name textbox ref found');
      assertActionOk(await mcp.callTool('browser_fill', { target: '@' + nameRef, value: 'Ada' }));

      const selOk = await mcp.callTool('browser_select', { target: '#plan', value: 'pro' });
      assert.deepEqual(JSON.parse(selOk.content[0].text), ['pro']);
      const selDisabled = await mcp.callTool('browser_select', { target: '#plan', value: 'legacy' });
      assert.equal(selDisabled.isError, true);

      // Playwright selector parity: >> chaining + :has-text + role= + text= + xpath=
      assertActionOk(await mcp.callTool('browser_click', { target: '#panel >> button:has-text("Submit Order")' }));
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'clicked:Ada:pro');

      assertActionOk(await mcp.callTool('browser_click', { target: 'role=button[name="Save Draft"]' }));
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'saved');

      assertActionOk(await mcp.callTool('browser_hover', { target: 'text="Hover Me"' }));
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'hovered');

      // Occluded button rejected & names the intercepting element, and strict multi-match rejected
      const occ = await mcp.callTool('browser_click', { target: '#obscured-btn' });
      assert.equal(occ.isError, true);
      assert.match(occ.content[0].text, /intercepted by <div#cover>/i);

      const dup = await mcp.callTool('browser_text', { target: '.dup' });
      assert.equal(dup.isError, true);
      assert.match(dup.content[0].text, /multiple elements/i);

      // 4. Snapshot diff after mutation
      const diffChanged = parseSnap(await mcp.callTool('browser_snapshot', { diff: true }));
      assert.equal(diffChanged.snapshotIsDiff, true);
      assert.equal(diffChanged.snapshotChanged, true);
      assert.match(diffChanged.snapshot, /^\+/m);

      // 5. Type (pipelined key events + emoji) & press chords
      assertActionOk(await mcp.callTool('browser_type', { target: '#typer', text: 'Hi!😀' }));
      const typedVal = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("typer").value' })).content[0].text).value;
      assert.equal(typedVal, 'Hi!😀');
      const keysLog = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__keys' })).content[0].text).value;
      assert.equal(keysLog.length, 4);
      assert.equal(keysLog[0].code, 'KeyH');
      assert.equal(keysLog[2].code, 'Digit1');

      assertActionOk(await mcp.callTool('browser_press', { target: '#typer', key: 'Control+a' }));
      assertActionOk(await mcp.callTool('browser_press', { key: 'Backspace' }));
      const afterBs = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("typer").value' })).content[0].text).value;
      assert.equal(afterBs, '');

      // 6. JS dialog auto-dismiss does not hang
      assertActionOk(await mcp.callTool('browser_click', { target: 'xpath=//button[@id="dialog-btn"]' }));
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'after-alert');

      // 7. Wait for delayed element + wait ms
      assertActionOk(await mcp.callTool('browser_click', { target: '#delay-btn' }));
      assert.equal((await mcp.callTool('browser_wait', { target: '#late', timeout: 5000 })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: '#late' })).content[0].text, 'Appeared!');
      assert.equal((await mcp.callTool('browser_wait', { target: 25 })).content[0].text, 'OK');

      // 8. Eval with Promise, BigInt, and circular reference
      const evAsync = JSON.parse((await mcp.callTool('browser_eval', { expression: 'Promise.resolve(21 * 2)' })).content[0].text);
      assert.equal(evAsync.value, 42);
      const evBigCirc = JSON.parse((await mcp.callTool('browser_eval', {
        expression: '(() => { const a = { n: 9007199254740993n }; a.self = a; return a; })()',
      })).content[0].text);
      assert.deepEqual(evBigCirc.value, { n: '9007199254740993', self: '[Circular]' });

      // 9. Navigation: click link -> back -> forward -> reload
      await mcp.callTool('browser_open', { url: srv.url + '/page2' });
      assert.equal((await mcp.callTool('browser_text', { target: '#p2' })).content[0].text, 'Arrived on page 2');
      const backRes = JSON.parse((await mcp.callTool('browser_back', {})).content[0].text);
      assert.equal(backRes.title, 'Parity Fixture');
      const fwdRes = JSON.parse((await mcp.callTool('browser_forward', {})).content[0].text);
      assert.equal(fwdRes.title, 'Page Two');
      const relRes = JSON.parse((await mcp.callTool('browser_reload', {})).content[0].text);
      assert.equal(relRes.title, 'Page Two');

      // 10. Multi-tab: new_tab, tabs, switch_tab, close_tab
      const nt = JSON.parse((await mcp.callTool('browser_new_tab', { url: srv.url + '/tall' })).content[0].text);
      assert.equal(nt.tabIndex, 1);
      const tabsList = JSON.parse((await mcp.callTool('browser_tabs', {})).content[0].text);
      assert.equal(tabsList.tabs.length, 2);
      assert.equal(tabsList.tabs[1].active, true);

      // 11. Screenshot: base64 + fullPage + saved file
      const shotB64 = await mcp.callTool('browser_screenshot', { fullPage: true });
      assert.equal(shotB64.content[0].type, 'image');
      const pngBuf = Buffer.from(shotB64.content[0].data, 'base64');
      assert.deepEqual(pngBuf.subarray(0, 8), PNG_SIG);
      const pngHeight = pngBuf.readUInt32BE(20);
      assert.ok(pngHeight >= 2000, `fullPage PNG height should be >= 2000, got ${pngHeight}`);

      const shotFile = await mcp.callTool('browser_screenshot', { path: 'sub/page.png' });
      assert.match(shotFile.content[0].text, /Saved screenshot to /);
      const savedBytes = await readFile(join(outDir, 'sub', 'page.png'));
      assert.deepEqual(savedBytes.subarray(0, 8), PNG_SIG);

      const sw = JSON.parse((await mcp.callTool('browser_switch_tab', { index: 0 })).content[0].text);
      assert.equal(sw.tabIndex, 0);
      await mcp.callTool('browser_close_tab', { index: 1 });
      assert.equal(JSON.parse((await mcp.callTool('browser_tabs', {})).content[0].text).tabs.length, 1);

      // 12. Close session
      const cl = JSON.parse((await mcp.callTool('browser_close', {})).content[0].text);
      assert.equal(cl.closed, true);
    } finally {
      await mcp.stop();
      await srv.close();
      await rm(outDir, { recursive: true, force: true });
    }
  });

  it('runs native CLI + native daemon (zero Node.js) with strict private ACLs/permissions', async () => {
    const srv = await startFixtureServer();
    const ddir = await mkdtemp(join(tmpdir(), 'bw-nat-daemon-'));
    const runCli = (...args) => execFileAsync(nativeBin, ['--daemon-dir', ddir, ...args], { timeout: 20000 });
    try {
      const openOut = await runCli('open', srv.url + '/', '--engine', 'chromium', '--json');
      assert.equal(JSON.parse(openOut.stdout).title, 'Parity Fixture');

      // Verify private permissions on daemon dir & socket/metadata
      if (process.platform === 'win32') {
        const { stdout: acl } = await execFileAsync('icacls.exe', [join(ddir, 'daemon.json')]);
        assert.doesNotMatch(acl, /BUILTIN\\Users|Everyone|NT AUTHORITY\\Authenticated Users/i, 'daemon.json ACL leaked: ' + acl);
      } else {
        const ds = await stat(ddir);
        assert.equal(ds.mode & 0o077, 0, 'daemon dir must be 0700');
        const ss = await stat(join(ddir, 'daemon.sock'));
        assert.equal(ss.mode & 0o077, 0, 'daemon.sock must be 0600');
      }

      const snapOut = await runCli('snapshot', '-i');
      const ref = snapOut.stdout.match(/button "Save Draft" \[ref=(e\d+)\]/)?.[1];
      assert.ok(ref, 'Interactive snapshot returned ref');
      await runCli('click', '@' + ref);
      const txtOut = await runCli('text', '#out');
      assert.equal(txtOut.stdout.trim(), 'saved');

      const stOut = await runCli('daemon', 'status', '--json');
      assert.equal(JSON.parse(stOut.stdout).running, true);

      await runCli('close');
      const stopOut = await runCli('daemon', 'stop', '--json');
      assert.deepEqual(JSON.parse(stopOut.stdout), { stopped: true });
      const stAfter = await runCli('daemon', 'status', '--json');
      assert.equal(JSON.parse(stAfter.stdout).running, false);

      // CLI strict validation regressions (tab index injection, invalid engine, invalid flags)
      await assert.rejects(() => runCli('tab', 'switch', '0,"session":"victim"'));
      await assert.rejects(() => runCli('open', srv.url + '/', '--engine', 'bogus'));
      await assert.rejects(() => runCli('status', '--diff'));
      await assert.rejects(() => runCli('open', srv.url + '/', '--timeout', 'abc'));
    } finally {
      await runCli('daemon', 'stop').catch(() => {});
      await srv.close();
      await rm(ddir, { recursive: true, force: true });
    }
  });

  it('passes adversarial audit regressions (concurrency, eval once & -0, selectors, popup tabs, idle daemon client, URL/path)', async () => {
    const srv = createServer((req, res) => {
      const u = new URL(req.url, 'http://127.0.0.1');
      if (u.pathname === '/popup') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end('<!doctype html><html><head><title>Popup Target</title></head><body><h1>Popup</h1></body></html>');
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>Audit Regressions</title></head><body>
        <p>&nbsp;</p>
        <div id="box"><button id="casebtn">Save Changes</button></div>
        <label><input type="radio" name="r" id="r1"> Option One</label>
        <img src="data:image/gif;base64,R0lGODlhAQABAAAAACw=" alt="Company Logo" width="10" height="10">
        <input type="submit" id="sub" value="Go Now">
        <button id="pop" onclick="window.open('/popup', '_blank')">Open Popup</button>
      </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const outDir = await mkdtemp(join(tmpdir(), 'bw-audit-reg-'));
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--timeout', '1500']);
    try {
      await mcp.rpc('initialize', { protocolVersion: '2024-11-05' });
      await mcp.callTool('browser_open', { url: base + '/' });

      // 1. NBSP-only paragraph matches JS snapshot.js (no stray "\u00a0")
      const snap = parseSnap(await mcp.callTool('browser_snapshot', {}));
      assert.doesNotMatch(snap.snapshot, /\\u00a0|\u00a0/);

      // 2. Single-execution eval on circular/BigInt + eval('-0') -> 0 + eval('undefined') -> {}
      const evOnce = JSON.parse((await mcp.callTool('browser_eval', {
        expression: '(() => { window.__c = (window.__c || 0) + 1; const o = { c: window.__c, n: 1n }; o.self = o; return o; })()',
      })).content[0].text);
      assert.equal(evOnce.value.c, 1);
      const countAfter = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__c' })).content[0].text);
      assert.equal(countAfter.value, 1, 'Circular/BigInt eval must execute strictly once');

      const negZero = JSON.parse((await mcp.callTool('browser_eval', { expression: '-0' })).content[0].text);
      assert.equal(negZero.value, 0);
      const undefRes = JSON.parse((await mcp.callTool('browser_eval', { expression: 'undefined' })).content[0].text);
      assert.deepEqual(undefRes, {});

      // 3. Expanded Playwright selectors
      assert.equal((await mcp.callTool('browser_text', { target: 'role=button[name="save changes"i]' })).content[0].text, 'Save Changes');
      assertActionOk(await mcp.callTool('browser_click', { target: 'role=radio[name="Option One"]' }));
      assert.equal((await mcp.callTool('browser_wait', { target: 'role=img[name="Company Logo"]' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: 'button:has-text(Save Changes)' })).content[0].text, 'Save Changes');
      assert.equal((await mcp.callTool('browser_wait', { target: 'text=Go Now' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: '//button[@id="casebtn"]' })).content[0].text, 'Save Changes');

      // 4. Popup tab opened via window.open reports live URL & title
      await mcp.callTool('browser_click', { target: '#pop' });
      await mcp.callTool('browser_wait', { target: 300 });
      const tabs = JSON.parse((await mcp.callTool('browser_tabs', {})).content[0].text).tabs;
      assert.equal(tabs.length, 2);
      assert.ok(tabs[1].url.endsWith('/popup'), 'Popup URL: ' + tabs[1].url);
      assert.equal(tabs[1].title, 'Popup Target');

      // 5. Malformed URLs & trailing-slash / superscript screenshot paths rejected pre-dispatch
      for (const badU of ['http://foo bar', 'http://example.com:notaport/']) {
        const r = await mcp.callTool('browser_open', { url: badU });
        assert.equal(r.isError, true);
        assert.match(r.content[0].text, /Invalid URL/);
      }
      const trailRes = await mcp.callTool('browser_screenshot', { path: 'subdir/' });
      assert.equal(trailRes.isError, true);
      assert.match(trailRes.content[0].text, /MCP output directory/);
      if (process.platform === 'win32') {
        const supRes = await mcp.callTool('browser_screenshot', { path: 'com\u00b9.png' });
        assert.equal(supRes.isError, true);
        assert.match(supRes.content[0].text, /MCP output directory/);
      }

      // 6. Non-blocking ping during 30s browser_wait AND browser_close interrupts active wait!
      const waitId = 9001;
      const pingId = 9002;
      const closeId = 9003;
      mcp.rawWrite(JSON.stringify({ jsonrpc: '2.0', id: waitId, method: 'tools/call', params: { name: 'browser_wait', arguments: { target: 30000 } } }) + '\n');
      const tPing = performance.now();
      mcp.rawWrite(JSON.stringify({ jsonrpc: '2.0', id: pingId, method: 'ping' }) + '\n');
      const pingReply = await mcp.nextMsg(2000);
      assert.equal(pingReply.id, pingId, 'ping must reply immediately without waiting for 30s browser_wait');
      assert.ok(performance.now() - tPing < 1500);

      // Now send browser_close to interrupt the 30s wait quickly!
      const tClose = performance.now();
      mcp.rawWrite(JSON.stringify({ jsonrpc: '2.0', id: closeId, method: 'tools/call', params: { name: 'browser_close', arguments: {} } }) + '\n');
      const rA = await mcp.nextMsg(5000);
      const rB = await mcp.nextMsg(5000);
      const ids = [rA.id, rB.id].sort((a, b) => a - b);
      assert.deepEqual(ids, [waitId, closeId]);
      assert.ok(performance.now() - tClose < 3000, 'browser_close must interrupt active 30s browser_wait');
    } finally {
      await mcp.stop();
      await new Promise(r => srv.close(r));
      await rm(outDir, { recursive: true, force: true });
    }
  });

  it('passes deep Playwright parity, Copilot MCP, Shadow DOM, iframe, and C safety regressions', async () => {
    const srv = createServer((req, res) => {
      const u = new URL(req.url, 'http://127.0.0.1');
      if (u.pathname === '/child-frame') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end(`<!doctype html><html><head><title>Child Frame</title></head><body>
          <button id="if-btn" onclick="window.parent.__log.push('if-clicked'); this.textContent='Iframe Done'">Iframe Action</button>
          <input id="if-in" aria-label="Iframe Input" value="">
        </body></html>`);
        return;
      }
      if (u.pathname === '/leave-dest') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end('<!doctype html><html><head><title>Left Cleanly</title></head><body><h1 id="arrived">Arrived</h1></body></html>');
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>Deep Parity</title>
        <style>
          body { margin: 0; padding-top: 90px; }
          #sticky { position: fixed; top: 0; left: 0; right: 0; height: 80px; background: #111; color: #fff; z-index: 100; }
          #transient-wrap { position: relative; width: 160px; height: 40px; }
          #transient-btn { position: absolute; inset: 0; }
          #transient-cover { position: absolute; inset: 0; background: rgba(0,0,0,0.4); z-index: 10; }
          #perm-wrap { position: relative; width: 160px; height: 40px; }
          #perm-btn { position: absolute; inset: 0; }
          #perm-cover { position: absolute; inset: 0; background: rgba(0,0,0,0.6); z-index: 10; }
        </style></head><body>
        <div id="sticky">Sticky Header</div>
        <div id="shadow-host"></div>
        <iframe id="child" src="/child-frame" style="width:320px;height:120px;border:2px solid #444;padding:4px"></iframe>

        <div id="role-box">
          <button id="b-save" onclick="window.__log.push('save')">Save</button>
          <button id="b-save-as" onclick="window.__log.push('save-as')">Save As</button>
          <input id="chk-on" type="checkbox" checked aria-label="Enable Sync">
          <input id="chk-off" type="checkbox" aria-label="Enable Beta">
          <button data-testid="hero-cta" id="cta-btn" onclick="window.__log.push('cta')">Launch Now</button>
          <button class="vis-btn" style="display:none">Hidden Dup</button>
          <button class="vis-btn" onclick="window.__log.push('vis')">Visible Dup</button>
        </div>

        <div id="transient-wrap">
          <button id="transient-btn" onclick="window.__log.push('transient-ok')">Wait Click</button>
          <div id="transient-cover"></div>
        </div>
        <div id="perm-wrap">
          <button id="perm-btn">Perm Blocked</button>
          <div id="perm-cover"></div>
        </div>

        <input id="ro-in" type="text" readonly value="locked">
        <input id="date-in" type="date">
        <input id="color-in" type="color" value="#000000">
        <input id="range-in" type="range" min="0" max="100" value="10">
        <input id="num-in" type="number" value="5">
        <input id="clr-in" type="text" value="clear me">
        <textarea id="tab-ta"></textarea>
        <input id="code-in" type="text">
        <select id="dyn-sel"><option value="a">Alpha</option></select>

        <div style="height:1400px"></div>
        <button id="below-fold" onclick="window.__log.push('below-fold')">Below Fold</button>
        <div id="msg-log"></div>

        <script>
          window.__log = [];
          window.__codeEvents = [];
          window.addEventListener('message', e => { window.__log.push(e.data); });
          document.getElementById('code-in').addEventListener('keydown', e => {
            window.__codeEvents.push({ key: e.key, code: e.code, shift: e.shiftKey });
          });
          const host = document.getElementById('shadow-host');
          const sr = host.attachShadow({ mode: 'open' });
          sr.innerHTML = '<button id="sh-btn" data-testid="sh-cta">Shadow Click</button>';
          sr.getElementById('sh-btn').addEventListener('click', () => window.__log.push('shadow-clicked'));
        </script>
      </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const outDir = await mkdtemp(join(tmpdir(), 'bw-deep-parity-'));
    try {
      const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--timeout', '1500']);
      try {
      // 1. Copilot/VS Code MCP protocol negotiation + schema completeness + arguments:null
      const i1 = await mcp.rpc('initialize', { protocolVersion: '2025-11-25' });
      assert.equal(i1.result.protocolVersion, '2025-11-25');
      assert.equal(i1.result.serverInfo.version, '0.12.0');
      const i2 = await mcp.rpc('initialize', { protocolVersion: '2025-06-18' });
      assert.equal(i2.result.protocolVersion, '2025-06-18');
      const i3 = await mcp.rpc('initialize', { protocolVersion: '2099-01-01' });
      assert.equal(i3.result.protocolVersion, '2025-11-25');

      const listed = await mcp.rpc('tools/list', {});
      for (const tool of listed.result.tools) {
        for (const [k, prop] of Object.entries(tool.inputSchema.properties)) {
          assert.ok(typeof prop.description === 'string' && prop.description.length > 0,
            `Missing description on ${tool.name}.${k}`);
        }
      }
      const nullArgsRes = await mcp.rpc('tools/call', { name: 'browser_tabs', arguments: null });
      assert.equal(nullArgsRes.result.isError, true);
      assert.match(nullArgsRes.result.content[0].text, /No open session/);

      // 2. Open with >5,000-char URL (verifies 8192-byte URL buffer with zero truncation)
      const longQ = 'x'.repeat(5000);
      const longOpen = JSON.parse((await mcp.callTool('browser_open', { url: `${base}/?q=${longQ}` })).content[0].text);
      assert.ok(longOpen.url.includes(longQ), '5000-char query string must not be truncated');

      // 3. Open Shadow DOM piercing: plain CSS, data-testid=, role=, and snapshot @ref
      assertActionOk(await mcp.callTool('browser_click', { target: '#sh-btn' }));
      assertActionOk(await mcp.callTool('browser_click', { target: 'data-testid=sh-cta' }));
      assertActionOk(await mcp.callTool('browser_click', { target: 'role=button[name="Shadow Click"]' }));

      // 4. Same-origin iframe: ARIA snapshot includes child iframe + click via @ref AND enter-frame
      const snap = parseSnap(await mcp.callTool('browser_snapshot', {}));
      assert.match(snap.snapshot, /button "Iframe Action" \[ref=e\d+\]/);
      const ifRef = snap.snapshot.match(/button "Iframe Action" \[ref=(e\d+)\]/)?.[1];
      assert.ok(ifRef, 'Child iframe button ref present in snapshot');
      assertActionOk(await mcp.callTool('browser_click', { target: '@' + ifRef }));
      assertActionOk(await mcp.callTool('browser_click', { target: 'iframe#child >> internal:control=enter-frame >> #if-btn' }));

      // 5. Sticky header scroll-into-view (block: 'center') click
      assertActionOk(await mcp.callTool('browser_click', { target: '#below-fold' }));

      // 6. Exact Playwright role=, regex text=, data-testid=, id=, :visible
      assertActionOk(await mcp.callTool('browser_click', { target: 'role=button[name="Save"]' }));
      assert.equal((await mcp.callTool('browser_text', { target: 'role=button[name="save"i]' })).content[0].text, 'Save');
      assertActionOk(await mcp.callTool('browser_click', { target: 'role=button[name=/save\\s+as/i]' }));
      assert.equal((await mcp.callTool('browser_wait', { target: 'role=checkbox[checked=true]' })).content[0].text, 'OK');
      const badRole = await mcp.callTool('browser_click', { target: 'role=button[name="Save" exact=true]' });
      assert.equal(badRole.isError, true);
      assertActionOk(await mcp.callTool('browser_click', { target: 'data-testid=hero-cta' }));
      assert.equal((await mcp.callTool('browser_text', { target: 'id=cta-btn' })).content[0].text, 'Launch Now');
      assertActionOk(await mcp.callTool('browser_click', { target: '.vis-btn:visible' }));
      assert.equal((await mcp.callTool('browser_text', { target: 'text=/Launch\\s+Now/i' })).content[0].text, 'Launch Now');

      // 7. Transient overlay auto-wait vs permanently obscured timeout
      await mcp.callTool('browser_eval', {
        expression: 'setTimeout(() => document.getElementById("transient-cover").remove(), 140)',
      });
      assertActionOk(await mcp.callTool('browser_click', { target: '#transient-btn' }));
      const permOcc = await mcp.callTool('browser_click', { target: '#perm-btn' });
      assert.equal(permOcc.isError, true);
      assert.match(permOcc.content[0].text, /intercepted by <div#perm-cover>/i);

      // 8. Fill: readonly auto-wait, date/color/range/number, number rejection, empty clear
      await mcp.callTool('browser_eval', {
        expression: 'setTimeout(() => { document.getElementById("ro-in").readOnly = false; }, 120)',
      });
      assertActionOk(await mcp.callTool('browser_fill', { target: '#ro-in', value: 'unlocked' }));
      assertActionOk(await mcp.callTool('browser_fill', { target: '#date-in', value: '2026-12-29' }));
      assertActionOk(await mcp.callTool('browser_fill', { target: '#color-in', value: '#ff3366' }));
      assertActionOk(await mcp.callTool('browser_fill', { target: '#range-in', value: '75' }));
      assertActionOk(await mcp.callTool('browser_fill', { target: '#num-in', value: '42.5' }));
      const badNum = await mcp.callTool('browser_fill', { target: '#num-in', value: 'not-a-num' });
      assert.equal(badNum.isError, true);
      assertActionOk(await mcp.callTool('browser_fill', { target: '#clr-in', value: '' }));
      const formVals = JSON.parse((await mcp.callTool('browser_eval', {
        expression: '({ ro: document.getElementById("ro-in").value, d: document.getElementById("date-in").value, c: document.getElementById("color-in").value, r: document.getElementById("range-in").value, n: document.getElementById("num-in").value, clr: document.getElementById("clr-in").value })',
      })).content[0].text).value;
      assert.deepEqual(formVals, { ro: 'unlocked', d: '2026-12-29', c: '#ff3366', r: '75', n: '42.5', clr: '' });

      // 9. Select by label fallback + auto-wait for dynamically added option
      await mcp.callTool('browser_eval', {
        expression: 'setTimeout(() => { const o = document.createElement("option"); o.value = "b"; o.textContent = "Beta Plan"; document.getElementById("dyn-sel").appendChild(o); }, 120)',
      });
      const selDyn = await mcp.callTool('browser_select', { target: '#dyn-sel', value: 'Beta Plan' });
      assert.deepEqual(JSON.parse(selDyn.content[0].text), ['b']);

      // 10. Type literal '\t' + physical KeyboardEvent.code keys
      assertActionOk(await mcp.callTool('browser_type', { target: '#tab-ta', text: 'a\tb' }));
      const taVal = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("tab-ta").value' })).content[0].text).value;
      assert.equal(taVal, 'a\tb');
      assertActionOk(await mcp.callTool('browser_press', { target: '#code-in', key: 'KeyA' }));
      assertActionOk(await mcp.callTool('browser_press', { target: '#code-in', key: 'Shift+KeyA' }));
      assertActionOk(await mcp.callTool('browser_press', { target: '#code-in', key: 'Digit5' }));
      assertActionOk(await mcp.callTool('browser_press', { target: '#code-in', key: 'Shift+Digit1' }));
      assertActionOk(await mcp.callTool('browser_press', { target: '#code-in', key: 'Numpad1' }));
      const cEvs = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__codeEvents' })).content[0].text).value;
      assert.deepEqual(cEvs.map(e => [e.key, e.code]), [['a', 'KeyA'], ['A', 'KeyA'], ['5', 'Digit5'], ['!', 'Digit1'], ['End', 'Numpad1']]);

      // 11. Eval Error serialization
      const errEv = JSON.parse((await mcp.callTool('browser_eval', { expression: 'new TypeError("bad input")' })).content[0].text).value;
      assert.equal(errEv.name, 'TypeError');
      assert.equal(errEv.message, 'bad input');
      assert.ok(typeof errEv.stack === 'string' && errEv.stack.length > 0);

      // Verify action log
      const log = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__log' })).content[0].text).value;
      assert.deepEqual(log, [
        'shadow-clicked', 'shadow-clicked', 'shadow-clicked',
        'if-clicked', 'if-clicked',
        'below-fold', 'save', 'save-as', 'cta', 'vis', 'transient-ok',
      ]);

      // 12. beforeunload dialog does not hang navigation
      await mcp.callTool('browser_eval', {
        expression: 'window.addEventListener("beforeunload", e => { e.preventDefault(); e.returnValue = ""; })',
      });
      const left = JSON.parse((await mcp.callTool('browser_open', { url: base + '/leave-dest' })).content[0].text);
      assert.equal(left.title, 'Left Cleanly');

      // 13. Close tab immediately followed by browser_tabs produces zero ghost tabs
      await mcp.callTool('browser_new_tab', { url: base + '/leave-dest' });
      await mcp.callTool('browser_close_tab', { index: 1 });
      const tabsAfterClose = JSON.parse((await mcp.callTool('browser_tabs', {})).content[0].text).tabs;
      assert.equal(tabsAfterClose.length, 1);

      // 14. Cross-session MCP concurrency + notifications/cancelled
      await mcp.callTool('browser_open', { session: 'conc-a', url: base + '/leave-dest' });
      await mcp.callTool('browser_open', { session: 'conc-b', url: base + '/leave-dest' });
      const slowId = 7001;
      const fastId = 7002;
      mcp.rawWrite(JSON.stringify({ jsonrpc: '2.0', id: slowId, method: 'tools/call', params: { name: 'browser_wait', arguments: { session: 'conc-a', target: 15000 } } }) + '\n');
      const tFast = performance.now();
      mcp.rawWrite(JSON.stringify({ jsonrpc: '2.0', id: fastId, method: 'tools/call', params: { name: 'browser_eval', arguments: { session: 'conc-b', expression: '100 + 23' } } }) + '\n');
      const fastReply = await mcp.nextMsg(4000);
      assert.equal(fastReply.id, fastId, 'conc-b must NOT block behind conc-a 15s wait');
      assert.equal(JSON.parse(fastReply.result.content[0].text).value, 123);
      assert.ok(performance.now() - tFast < 2500);

      // Cancel conc-a via MCP notifications/cancelled
      const tCancel = performance.now();
      mcp.rawWrite(JSON.stringify({ jsonrpc: '2.0', method: 'notifications/cancelled', params: { requestId: slowId } }) + '\n');
      const cancelReply = await mcp.nextMsg(4000);
      assert.equal(cancelReply.id, slowId);
      assert.equal(cancelReply.result.isError, true);
      assert.match(cancelReply.result.content[0].text, /cancelled/i);
      assert.ok(performance.now() - tCancel < 2500);

      await mcp.callTool('browser_close', { session: 'conc-a' });
      await mcp.callTool('browser_close', { session: 'conc-b' });
      await mcp.callTool('browser_close', {});
      } finally {
        await mcp.stop();
      }

      // 15. Piped stdin EOF drain (must NOT abort queued requests on normal EOF!)
      const drainChild = spawn(nativeBin, ['mcp', '--engine', 'chromium'], {
        stdio: ['pipe', 'pipe', 'pipe'],
        env: { ...process.env, BLOODWRIGHT_MCP_OUTPUT_DIR: outDir },
      });
      const outChunks = [];
      drainChild.stdout.on('data', d => outChunks.push(d));
      const script = [
        { jsonrpc: '2.0', id: 1, method: 'initialize', params: { protocolVersion: '2025-11-25' } },
        { jsonrpc: '2.0', id: 2, method: 'tools/call', params: { name: 'browser_open', arguments: { url: base + '/leave-dest' } } },
        { jsonrpc: '2.0', id: 3, method: 'tools/call', params: { name: 'browser_eval', arguments: { expression: '6 * 7' } } },
        { jsonrpc: '2.0', id: 4, method: 'tools/call', params: { name: 'browser_close', arguments: {} } },
      ].map(m => JSON.stringify(m)).join('\n') + '\n';
      drainChild.stdin.end(script);
      const code = await new Promise(res => drainChild.once('exit', res));
      assert.equal(code, 0);
      const lines = Buffer.concat(outChunks).toString('utf8').trim().split('\n').map(l => JSON.parse(l));
      assert.equal(lines.length, 4, 'All 4 piped MCP requests must complete cleanly before EOF exit');
      assert.equal(lines.find(m => m.id === 3).result.isError, undefined);
      assert.equal(JSON.parse(lines.find(m => m.id === 3).result.content[0].text).value, 42);
    } finally {
      await new Promise(r => srv.close(r));
      await rm(outDir, { recursive: true, force: true });
    }
  });

  it('exercises v0.4.0 console/network rings, browser_batch security, CLI run, and --warm standby pool', async () => {
    const outDir = await mkdtemp(join(tmpdir(), 'bw-v040-out-'));
    const srv = createServer((req, res) => {
      if (req.url === '/ok-api') {
        res.writeHead(200, { 'content-type': 'application/json' });
        res.end('{"ok":true}');
        return;
      }
      if (req.url === '/missing-api') {
        res.writeHead(404, { 'content-type': 'application/json' });
        res.end('{"error":"not found"}');
        return;
      }
      if (req.url === '/boom-api') {
        res.writeHead(500, { 'content-type': 'text/plain' });
        res.end('server crash');
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>v0.4.0 Telemetry</title></head>
        <body>
          <h1>Telemetry App</h1>
          <input id="q" aria-label="Query">
          <button id="go" onclick="document.getElementById('res').textContent='ran:' + document.getElementById('q').value">Run</button>
          <div id="res">idle</div>
          <script>
            console.log('boot', 42, null);
            console.warn('careful-warn');
            console.error('fatal-console-err');
            setTimeout(() => { throw new Error('uncaught-boom'); }, 10);
            fetch('/ok-api');
            fetch('/missing-api');
            fetch('/boom-api');
          </script>
        </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    try {
      // 1. --warm standby MCP server: warm-up in background -> fast browser_open + console + network + batch
      const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir, BLOODWRIGHT_WARM: '1' });
      try {
        const init = await mcp.rpc('initialize', { protocolVersion: '2025-11-25' });
        assert.equal(init.result.serverInfo.version, '0.12.0');
        // Allow standby Chromium to finish pre-warming
        await new Promise(r => setTimeout(r, 600));

        const tOpen = performance.now();
        const opened = await mcp.callTool('browser_open', { url: base + '/' });
        const openMs = performance.now() - tOpen;
        assert.equal(opened.isError, undefined);
        assert.equal(JSON.parse(opened.content[0].text).title, 'v0.4.0 Telemetry');
        assert.ok(openMs < 1500, `warm open should be fast, got ${openMs.toFixed(1)}ms`);

        // Let async fetches & uncaught error fire
        await mcp.callTool('browser_wait', { target: 150 });

        // 2. browser_console ring buffer + level filter + clear
        const allCon = JSON.parse((await mcp.callTool('browser_console', {})).content[0].text);
        assert.ok(allCon.messages.some(m => m.level === 'log' && m.text.includes('boot 42 null')));
        assert.ok(allCon.messages.some(m => m.level === 'warning' && m.text.includes('careful-warn')));
        assert.ok(allCon.messages.some(m => m.level === 'error' && m.text.includes('fatal-console-err')));
        assert.ok(allCon.messages.some(m => m.level === 'error' && m.text.includes('uncaught-boom')));

        const errCon = JSON.parse((await mcp.callTool('browser_console', { level: 'error', clear: true })).content[0].text);
        assert.ok(errCon.messages.length >= 2);
        assert.ok(errCon.messages.every(m => m.level === 'error'));
        const afterClearCon = JSON.parse((await mcp.callTool('browser_console', {})).content[0].text);
        assert.equal(afterClearCon.count, 0);

        // 3. browser_network ring buffer + filter + clear
        const allNet = JSON.parse((await mcp.callTool('browser_network', {})).content[0].text);
        assert.ok(allNet.requests.some(r => r.url.endsWith('/ok-api') && r.status === 200));
        assert.ok(allNet.requests.some(r => r.url.endsWith('/missing-api') && r.status === 404));
        assert.ok(allNet.requests.some(r => r.url.endsWith('/boom-api') && r.status === 500));

        const errNet = JSON.parse((await mcp.callTool('browser_network', { filter: 'errors' })).content[0].text);
        assert.ok(errNet.requests.length >= 2);
        assert.ok(errNet.requests.every(r => r.failed || r.status >= 400));
        const only5xx = JSON.parse((await mcp.callTool('browser_network', { filter: '5xx', clear: true })).content[0].text);
        assert.equal(only5xx.requests.length, 1);
        assert.equal(only5xx.requests[0].status, 500);
        const afterClearNet = JSON.parse((await mcp.callTool('browser_network', {})).content[0].text);
        assert.equal(afterClearNet.count, 0);

        // 4. browser_batch security & multi-step execution
        const nestedReject = await mcp.callTool('browser_batch', {
          steps: [{ tool: 'browser_batch', arguments: { steps: [{ tool: 'browser_tabs', arguments: {} }] } }],
        });
        assert.equal(nestedReject.isError, true);
        assert.match(nestedReject.content[0].text, /Nested browser_batch/);

        const urlReject = await mcp.callTool('browser_batch', {
          steps: [{ tool: 'browser_open', arguments: { url: 'file:///etc/passwd' } }],
        });
        assert.equal(urlReject.isError, true);
        assert.match(urlReject.content[0].text, /scheme not allowed/);

        const pathReject = await mcp.callTool('browser_batch', {
          steps: [{ tool: 'browser_screenshot', arguments: { path: '../escape.png' } }],
        });
        assert.equal(pathReject.isError, true);
        assert.match(pathReject.content[0].text, /MCP output directory/);

        const crossSessReject = await mcp.callTool('browser_batch', {
          session: 'default',
          steps: [{ tool: 'browser_eval', arguments: { session: 'other', expression: '1' } }],
        });
        assert.equal(crossSessReject.isError, true);
        assert.match(crossSessReject.content[0].text, /switch sessions/);

        // Duplicate JSON keys must be rejected (prevents C1 session-pinning bypass)
        mcp.rawWrite('{"jsonrpc":"2.0","id":8801,"method":"tools/call","params":{"name":"browser_eval","arguments":{"session":"","session":"other","expression":"1"}}}\n');
        const dupMsg = await mcp.nextMsg(4000);
        assert.equal(dupMsg.id, 8801);
        assert.equal(dupMsg.result.isError, true);
        assert.match(dupMsg.result.content[0].text, /Duplicate tool argument keys/);

        const batchOk = await mcp.callTool('browser_batch', {
          steps: [
            { tool: 'browser_fill', arguments: { target: '#q', value: 'turbo' } },
            { tool: 'browser_click', arguments: { target: '#go' } },
            { tool: 'browser_text', arguments: { target: '#res' } },
            { tool: 'browser_eval', arguments: { expression: 'document.getElementById("res").textContent' } },
          ],
        });
        assert.equal(batchOk.isError, undefined);
        const batchData = JSON.parse(batchOk.content[0].text);
        assert.equal(batchData.ok, true);
        assert.equal(batchData.completed, 4);
        assert.equal(batchData.results[2].result.text, 'ran:turbo');
        assert.equal(batchData.results[3].result.value, 'ran:turbo');

        // stopOnError: true halts at failing step
        const batchStop = await mcp.callTool('browser_batch', {
          stopOnError: true,
          steps: [
            { tool: 'browser_eval', arguments: { expression: '1 + 1' } },
            { tool: 'browser_eval', arguments: { expression: '(() => { throw new Error("step-fail"); })()' } },
            { tool: 'browser_eval', arguments: { expression: '2 + 2' } },
          ],
        });
        assert.equal(batchStop.isError, true);
        const stopData = JSON.parse(batchStop.content[0].text);
        assert.equal(stopData.ok, false);
        assert.equal(stopData.completed, 1);
        assert.equal(stopData.results.length, 2);

        await mcp.callTool('browser_close', {});
      } finally {
        await mcp.stop();
      }

      // 5. CLI `bloodwright run` (pretty-printed JSON file & stdin) + `console` + `network`
      const ddir = await mkdtemp(join(tmpdir(), 'bw-v040-cli-'));
      const runEnv = {
        ...process.env,
        BLOODWRIGHT_DAEMON_DIR: ddir,
        ...(process.env.BLOODWRIGHT_TEST_CHROME ? { BLOODWRIGHT_BROWSER_PATH: process.env.BLOODWRIGHT_TEST_CHROME } : {}),
      };
      const cliRun = (args, stdinData) => new Promise((res, rej) => {
        const c = spawn(nativeBin, args, { env: runEnv, stdio: ['pipe', 'pipe', 'pipe'] });
        const o = [], e = [];
        c.stdout.on('data', d => o.push(d));
        c.stderr.on('data', d => e.push(d));
        c.on('error', rej);
        c.on('close', code => res({ code, out: Buffer.concat(o).toString(), err: Buffer.concat(e).toString() }));
        if (stdinData !== undefined) c.stdin.end(stdinData);
        else c.stdin.end();
      });
      try {
        const prettySteps = JSON.stringify([
          { method: 'open', params: { url: base + '/', engine: 'chromium' } },
          { method: 'wait', params: { target: 120 } },
          { method: 'fill', params: { target: '#q', value: 'cli-batch' } },
          { method: 'click', params: { target: '#go' } },
          { method: 'text', params: { target: '#res' } },
        ], null, 2);
        const rBatch = await cliRun(['--json', 'run', '-'], prettySteps);
        assert.equal(rBatch.code, 0, rBatch.err);
        const bRes = JSON.parse(rBatch.out);
        assert.equal(bRes.ok, true);
        assert.equal(bRes.completed, 5);
        assert.equal(bRes.results[4].result.text, 'ran:cli-batch');

        const rCon = await cliRun(['console', '--level', 'error']);
        assert.equal(rCon.code, 0, rCon.err);
        assert.match(rCon.out, /fatal-console-err/);

        const rNet = await cliRun(['network', '--errors']);
        assert.equal(rNet.code, 0, rNet.err);
        assert.match(rNet.out, /404/);
        assert.match(rNet.out, /500/);

        // Failed batch must return non-zero exit code and report step error, and object scripts honor CLI flags
        const objFailScript = JSON.stringify({
          steps: [
            { method: 'eval', params: { expression: '(() => { throw new Error("cli-boom"); })()' } },
            { method: 'eval', params: { expression: '99' } },
          ],
        }, null, 2);
        const rFail = await cliRun(['--continue-on-error', 'run', '-'], objFailScript);
        assert.equal(rFail.code, 1, 'Failed batch must exit non-zero');
        assert.match(rFail.out, /batch failed: 1\/2 steps completed/);
        assert.match(rFail.out, /cli-boom/);

        await cliRun(['close']);
      } finally {
        await cliRun(['daemon', 'stop']).catch(() => {});
        await rm(ddir, { recursive: true, force: true }).catch(() => {});
      }
    } finally {
      await new Promise(r => srv.close(r));
      await rm(outDir, { recursive: true, force: true });
    }
  });

  it('exercises v0.4.1 cross-origin OOPIFs, persistent profiles, force/xy click, actionable errors, eval stdin/file, config & peer resolution', async () => {
    const outDir = await mkdtemp(join(tmpdir(), 'bw-v041-out-'));
    const profDir = await mkdtemp(join(tmpdir(), 'bw-v041-prof-'));
    const cfgDir = await mkdtemp(join(tmpdir(), 'bw-v041-cfg-'));

    // Cross-origin OOPIF server (bound on localhost, embedded by 127.0.0.1 -> genuine cross-origin OOPIF!)
    const oopifSrv = createServer((req, res) => {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>Word Online Editor</title></head><body style="margin:0;padding:12px">
        <h2 id="oo-heading">Document Editor</h2>
        <input id="oo-input" aria-label="Doc Title" value="Untitled" />
        <select id="oo-font" aria-label="Font"><option value="calibri">Calibri</option><option value="aptos">Aptos</option></select>
        <button id="oo-save" onclick="document.getElementById('oo-status').textContent='saved:' + document.getElementById('oo-input').value + ':' + document.getElementById('oo-font').value">Save Doc</button>
        <div id="oo-status">idle</div>
        <script>window.editorMarker = 'cross-origin-ok';</script>
      </body></html>`);
    });
    await new Promise(r => oopifSrv.listen(0, '127.0.0.1', r));
    const oopifPort = oopifSrv.address().port;

    // Main host server (127.0.0.1 embedding http://localhost:<oopifPort> + same-origin iframe + overlays + auth persistence)
    const hostSrv = createServer((req, res) => {
      if (req.url === '/same-child') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end(`<!doctype html><html><body><div id="so-text">same-origin-frame</div><script>window.soMarker = 777;</script></body></html>`);
        return;
      }
      if (req.url === '/scrolled-oo') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end(`<!doctype html><html><head><title>Scrolled OOPIF</title></head><body style="margin:0;padding:16px">
          <div style="height:2000px">Long M365 Document Header Spacer</div>
          <iframe id="scrolled-frame" name="ScrolledOO" src="http://localhost:${oopifPort}/editor" style="width:520px;height:220px;border:2px solid #333;display:block"></iframe>
        </body></html>`);
        return;
      }
      if (req.url === '/auth') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end(`<!doctype html><html><head><title>Auth Persistence</title></head><body><div id="auth-state">ready</div></body></html>`);
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>M365 Host</title></head><body style="margin:0;padding:16px">
        <h1>Host Shell</h1>
        <div style="position:relative;width:520px;height:220px">
          <iframe id="word-frame" name="WacFrame_Word_0" src="http://localhost:${oopifPort}/editor" style="width:520px;height:220px;border:4px solid #333;padding:6px;display:block"></iframe>
          <div id="oo-shield" class="host-veil" style="display:none;position:absolute;inset:0;background:rgba(255,0,0,0.2);z-index:20"></div>
        </div>
        <iframe id="hidden-oo" name="HiddenOO" src="http://localhost:${oopifPort}/hidden-secret" style="display:none"></iframe>
        <iframe id="vis-hidden-oo" name="VisHiddenOO" src="http://localhost:${oopifPort}/vis-hidden-secret" style="visibility:hidden;width:200px;height:80px;display:block"></iframe>
        <iframe id="same-frame" name="SameChild" src="/same-child" style="width:200px;height:60px;display:block"></iframe>
        <div style="position:relative;width:180px;height:44px;margin-top:8px">
          <button id="covered-btn" style="position:absolute;inset:0" onclick="document.getElementById('host-out').textContent='forced-click'">Covered Action</button>
          <div id="blocker" class="modal-shield top-layer" role="presentation" style="position:absolute;inset:0;background:rgba(0,0,0,0.2)"></div>
        </div>
        <button id="disabled-btn" disabled>Locked</button>
        <div id="hidden-box" style="display:none">Secret</div>
        <div id="canvas-zone" style="width:120px;height:40px;background:#eee;margin-top:8px" onclick="document.getElementById('host-out').textContent='xy-clicked'" onmouseenter="document.getElementById('hover-out').textContent='xy-hovered'">Canvas Zone</div>
        <div id="host-out">none</div>
        <div id="hover-out">none</div>
      </body></html>`);
    });
    await new Promise(r => hostSrv.listen(0, '127.0.0.1', r));
    const hostBase = `http://127.0.0.1:${hostSrv.address().port}`;

    try {
      // 1. Cross-origin OOPIF + Same-origin frame + Actionable errors + force/xy click via MCP
      const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--timeout', '1500']);
      try {
        await mcp.rpc('initialize', { protocolVersion: '2025-11-25' });

        // Security invariant: untrusted MCP browser_open & browser_batch MUST reject profile arg
        const rejProf = await mcp.callTool('browser_open', { url: hostBase + '/', profile: profDir });
        assert.equal(rejProf.isError, true);
        assert.match(rejProf.content[0].text, /Invalid tool argument: profile/);
        const rejBatchProf = await mcp.callTool('browser_batch', {
          steps: [{ tool: 'browser_open', arguments: { url: hostBase + '/', profile: profDir } }],
        });
        assert.equal(rejBatchProf.isError, true);
        assert.match(rejBatchProf.content[0].text, /Invalid tool argument: profile/);

        // Coordinate validation: half-coords, out-of-range, target+coords conflict, missing target+coords rejected
        const halfXy = await mcp.callTool('browser_click', { x: 10 });
        assert.equal(halfXy.isError, true);
        assert.match(halfXy.content[0].text, /x and y must both be provided/);
        const oobXy = await mcp.callTool('browser_click', { x: 100001, y: 10 });
        assert.equal(oobXy.isError, true);
        assert.match(oobXy.content[0].text, /Invalid/);
        const conflictXy = await mcp.callTool('browser_click', { target: '#canvas-zone', x: 10, y: 10 });
        assert.equal(conflictXy.isError, true);
        assert.match(conflictXy.content[0].text, /either target or x\/y coordinates, not both/i);
        const emptyClick = await mcp.callTool('browser_click', {});
        assert.equal(emptyClick.isError, true);
        assert.match(emptyClick.content[0].text, /Missing required tool argument: target/);

        const op = await mcp.callTool('browser_open', { url: hostBase + '/' });
        assert.equal(op.isError, undefined, op.content[0].text);

        // Give OOPIF a brief moment to finish attaching & loading
        await mcp.callTool('browser_wait', { target: 150 });

        // browser_frames lists main + cross-origin OOPIF + same-origin child
        const frRes = await mcp.callTool('browser_frames', {});
        assert.equal(frRes.isError, undefined, frRes.content[0].text);
        const frData = JSON.parse(frRes.content[0].text);
        assert.ok(frData.frames.length >= 3, `Expected >=3 frames, got ${JSON.stringify(frData.frames)}`);
        const ooFrame = frData.frames.find(f => f.crossOrigin && f.url.includes('localhost'));
        assert.ok(ooFrame, `Expected cross-origin localhost OOPIF in ${JSON.stringify(frData.frames)}`);
        const soFrame = frData.frames.find(f => !f.main && !f.crossOrigin && f.url.includes('/same-child'));
        assert.ok(soFrame, `Expected same-origin child frame in ${JSON.stringify(frData.frames)}`);

        // Unified snapshot automatically includes visible cross-origin OOPIF with unified @eN refs,
        // and MUST NOT leak hidden display:none cross-origin iframes!
        const snap = parseSnap(await mcp.callTool('browser_snapshot', {}));
        const snapTxt = snap.snapshot;
        assert.match(snapTxt, /iframe .* \[cross-origin frame=/);
        assert.match(snapTxt, /textbox "Doc Title" \[ref=(e\d+)\]/);
        assert.match(snapTxt, /button "Save Doc" \[ref=(e\d+)\]/);
        assert.ok(!snapTxt.includes('/hidden-secret'), 'Hidden display:none cross-origin iframe must not leak into unified snapshot');
        assert.ok(!snapTxt.includes('/vis-hidden-secret'), 'Hidden visibility:hidden cross-origin iframe must not leak into unified snapshot');

        // Explicit frame-scoped snapshot
        const frameSnap = parseSnap(await mcp.callTool('browser_snapshot', { frame: 'WacFrame_Word_0' }));
        assert.match(frameSnap.snapshot, /button "Save Doc" \[ref=(e\d+)\]/);

        // Re-take unified snapshot so @ooInputRef/@ooSaveRef are fresh in current ref ranges
        const snapFresh = parseSnap(await mcp.callTool('browser_snapshot', {}));
        const snapFreshTxt = snapFresh.snapshot;
        const ooInputRef = snapFreshTxt.match(/textbox "Doc Title"[^\n]*\[ref=(e\d+)\]/)?.[1];
        const ooSaveRef = snapFreshTxt.match(/button "Save Doc"[^\n]*\[ref=(e\d+)\]/)?.[1];
        assert.ok(ooInputRef && ooSaveRef, 'OOPIF refs must be present in unified snapshot');

        assertActionOk(await mcp.callTool('browser_fill', { target: '@' + ooInputRef, value: 'Quarterly Report' }));
        assert.deepEqual(JSON.parse((await mcp.callTool('browser_select', { target: '#oo-font', value: 'aptos', frame: 'WacFrame_Word_0' })).content[0].text), ['aptos']);

        // Cross-origin iframe occlusion check: host overlay over iframe must report exact host blocker & support force:true!
        await mcp.callTool('browser_eval', { expression: 'document.getElementById("oo-shield").style.display = "block"; 1' });
        const ooBlocked = await mcp.callTool('browser_click', { target: '@' + ooSaveRef });
        assert.equal(ooBlocked.isError, true);
        assert.match(ooBlocked.content[0].text, /intercepted by <div#oo-shield\.host-veil/);
        const ooForced = await mcp.callTool('browser_click', { target: '@' + ooSaveRef, force: true });
        assert.equal(ooForced.isError, undefined, ooForced.content[0].text);

        // Transient host overlay auto-wait: disappears after 150ms -> cross-origin click auto-waits and succeeds!
        await mcp.callTool('browser_eval', { expression: 'setTimeout(() => { document.getElementById("oo-shield").style.display = "none"; }, 150); 1' });
        assertActionOk(await mcp.callTool('browser_click', { target: '@' + ooSaveRef }));

        // Verify OOPIF state via frame-targeted text + eval (by name, URL substring, and CSS selector!)
        const ooText = await mcp.callTool('browser_text', { target: '#oo-status', frame: 'localhost' });
        assert.equal(ooText.content[0].text, 'saved:Quarterly Report:aptos');

        const ooEval = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.editorMarker + ":" + document.getElementById("oo-input").value', frame: 'iframe#word-frame' })).content[0].text);
        assert.equal(ooEval.value, 'cross-origin-ok:Quarterly Report');

        // Same-origin subframe eval in its own main world
        const soEval = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.soMarker', frame: 'SameChild' })).content[0].text);
        assert.equal(soEval.value, 777);

        // Actionable error messages: missing selector, hidden element, disabled element, and named overlay interceptor!
        const errMissing = await mcp.callTool('browser_click', { target: '#totally-missing-selector' });
        assert.equal(errMissing.isError, true);
        assert.match(errMissing.content[0].text, /No element matched selector "#totally-missing-selector"/);

        const errDisabled = await mcp.callTool('browser_click', { target: '#disabled-btn' });
        assert.equal(errDisabled.isError, true);
        assert.match(errDisabled.content[0].text, /is disabled/);

        const errHidden = await mcp.callTool('browser_click', { target: '#hidden-box' });
        assert.equal(errHidden.isError, true);
        assert.match(errHidden.content[0].text, /zero size|hidden/i);

        const errOverlay = await mcp.callTool('browser_click', { target: '#covered-btn' });
        assert.equal(errOverlay.isError, true);
        assert.match(errOverlay.content[0].text, /intercepted by <div#blocker\.modal-shield\.top-layer/);

        // Force click & force hover bypass overlay cleanly (Playwright force:true parity)!
        const forced = await mcp.callTool('browser_click', { target: '#covered-btn', force: true });
        assert.equal(forced.isError, undefined, forced.content[0].text);
        const forcedHover = await mcp.callTool('browser_hover', { target: '#covered-btn', force: true });
        assert.equal(forcedHover.isError, undefined, forcedHover.content[0].text);

        // Verify coordinate hover & coordinate click directly on #canvas-zone!
        const box = JSON.parse((await mcp.callTool('browser_eval', {
          expression: '(() => { const r = document.getElementById("canvas-zone").getBoundingClientRect(); return { x: Math.round(r.left + r.width / 2), y: Math.round(r.top + r.height / 2) }; })()',
        })).content[0].text).value;
        const xyHover = await mcp.callTool('browser_hover', { x: box.x, y: box.y });
        assert.equal(xyHover.isError, undefined, xyHover.content[0].text);
        assert.equal((await mcp.callTool('browser_text', { target: '#hover-out' })).content[0].text, 'xy-hovered');
        const xyClick = await mcp.callTool('browser_click', { x: box.x, y: box.y });
        assert.equal(xyClick.isError, undefined, xyClick.content[0].text);
        assert.equal((await mcp.callTool('browser_text', { target: '#host-out' })).content[0].text, 'xy-clicked');

        // Scrolled cross-origin iframe (scrollY > 1400): non-forced click MUST work with page coords!
        const opScroll = await mcp.callTool('browser_open', { url: hostBase + '/scrolled-oo' });
        assert.equal(opScroll.isError, undefined, opScroll.content[0].text);
        await mcp.callTool('browser_wait', { target: 150 });
        const scClick = await mcp.callTool('browser_click', { target: '#oo-save', frame: 'ScrolledOO' });
        assert.equal(scClick.isError, undefined, scClick.content[0].text);
        const scTxt = await mcp.callTool('browser_text', { target: '#oo-status', frame: 'ScrolledOO' });
        assert.equal(scTxt.content[0].text, 'saved:Untitled:calibri');

        // data: iframe inside about:blank MUST be treated as cross-origin, snapshotted, and clicked cleanly!
        const opBlank = await mcp.callTool('browser_open', { url: 'about:blank' });
        assert.equal(opBlank.isError, undefined, opBlank.content[0].text);
        await mcp.callTool('browser_eval', {
          expression: '(() => { document.body.innerHTML = `<div style="height:200px">pad</div><iframe id="d" src="data:text/html,<button id=db onclick=window.k=42>DataBtn</button>" style="width:200px;height:80px;display:block"></iframe>`; return 1; })()',
        });
        await mcp.callTool('browser_wait', { target: 150 });
        const dFrames = JSON.parse((await mcp.callTool('browser_frames', {})).content[0].text);
        const df = dFrames.frames.find(f => f.url.startsWith('data:'));
        assert.ok(df && df.crossOrigin === true, `Expected data: iframe to have crossOrigin:true, got ${JSON.stringify(dFrames.frames)}`);
        const dSnap = parseSnap(await mcp.callTool('browser_snapshot', {})).snapshot;
        assert.match(dSnap, /button "DataBtn" \[ref=(e\d+)\]/);
        const dBtnRef = dSnap.match(/button "DataBtn"[^\n]*\[ref=(e\d+)\]/)?.[1];
        assertActionOk(await mcp.callTool('browser_click', { target: '@' + dBtnRef }));
        const dEval = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.k', frame: String(df.index) })).content[0].text);
        assert.equal(dEval.value, 42);

        await mcp.callTool('browser_close', {});
      } finally {
        await mcp.stop();
      }

      // 2. Persistent --profile via trusted MCP server flag: cookie & localStorage survive close + full restart!
      const mcpP1 = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--profile', profDir]);
      try {
        await mcpP1.rpc('initialize', { protocolVersion: '2025-11-25' });
        const o1 = await mcpP1.callTool('browser_open', { url: hostBase + '/auth' });
        assert.equal(o1.isError, undefined, o1.content[0].text);
        await mcpP1.callTool('browser_eval', {
          expression: 'document.cookie = "m365_sess=persisted42; path=/; max-age=3600"; localStorage.setItem("work_tok", "jwt-abc-123"); "set"',
        });
        await mcpP1.callTool('browser_close', {});
      } finally {
        await mcpP1.stop();
      }

      const mcpP2 = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--profile', profDir]);
      try {
        await mcpP2.rpc('initialize', { protocolVersion: '2025-11-25' });
        const o2 = await mcpP2.callTool('browser_open', { url: hostBase + '/auth' });
        assert.equal(o2.isError, undefined, o2.content[0].text);
        const persisted = JSON.parse((await mcpP2.callTool('browser_eval', {
          expression: '({ cookie: document.cookie, tok: localStorage.getItem("work_tok") })',
        })).content[0].text).value;
        assert.match(persisted.cookie, /m365_sess=persisted42/);
        assert.equal(persisted.tok, 'jwt-abc-123');
        // Concurrent second MCP session on the same persistent profile MUST be rejected (prevents SingletonLock corruption)
        const conflictSess = await mcpP2.callTool('browser_open', { url: hostBase + '/auth', session: 'second-sess' });
        assert.equal(conflictSess.isError, true);
        assert.match(conflictSess.content[0].text, /Persistent profile is already in use/);
        await mcpP2.callTool('browser_close', {});
      } finally {
        await mcpP2.stop();
      }

      // 3. CLI: eval - (stdin), eval --file (with UTF-8 BOM), leading - and --, frames (--json), --frame, --force/--x/--y validation, config.json timeout, & persistent profile reuse!
      const ddir = await mkdtemp(join(tmpdir(), 'bw-v041-cli-'));
      const cfgPath = join(cfgDir, 'config.json');
      const scriptPath = join(cfgDir, 'eval-script.js');
      await writeFile(cfgPath, JSON.stringify({ engine: 'chromium', timeout: 450 }));
      await writeFile(scriptPath, '\uFEFF(() => { const x = "bom-ok"; return x + ":" + (6 * 7); })()');
      const runEnv = {
        ...process.env,
        BLOODWRIGHT_DAEMON_DIR: ddir,
        BLOODWRIGHT_CONFIG: cfgPath,
        ...(process.env.BLOODWRIGHT_TEST_CHROME ? { BLOODWRIGHT_BROWSER_PATH: process.env.BLOODWRIGHT_TEST_CHROME } : {}),
      };
      const cliRun = (args, stdinData, cwd) => new Promise((res, rej) => {
        const c = spawn(nativeBin, args, { env: runEnv, cwd, stdio: ['pipe', 'pipe', 'pipe'] });
        const o = [], e = [];
        c.stdout.on('data', d => o.push(d));
        c.stderr.on('data', d => e.push(d));
        c.on('error', rej);
        c.on('close', code => res({ code, out: Buffer.concat(o).toString(), err: Buffer.concat(e).toString() }));
        if (stdinData !== undefined) c.stdin.end(stdinData);
        else c.stdin.end();
      });
      try {
        // Invalid CLI coordinate formats & mutual exclusion (assert exact CLI validation errors, NOT daemon errors!)
        const badDot = await cliRun(['click', '--x', '.5', '--y', '10']);
        assert.equal(badDot.code, 1);
        assert.match(badDot.err, /Invalid --x coordinate/);
        const badLeadZero = await cliRun(['click', '--x', '01', '--y', '10']);
        assert.equal(badLeadZero.code, 1);
        assert.match(badLeadZero.err, /Invalid --x coordinate/);
        const badHalf = await cliRun(['click', '--x', '10']);
        assert.equal(badHalf.code, 1);
        assert.match(badHalf.err, /--x and --y must both be provided/);
        const badBoth = await cliRun(['click', '#canvas-zone', '--x', '10', '--y', '10']);
        assert.equal(badBoth.code, 1);
        assert.match(badBoth.err, /cannot specify both a target selector and --x\/--y/i);

        // Invalid persistent profile names MUST be rejected
        for (const badProf of ['.', '..', 'CON']) {
          const rBad = await cliRun(['open', '--profile', badProf, hostBase + '/']);
          assert.equal(rBad.code, 1, `Expected bad profile "${badProf}" to fail`);
          assert.match(rBad.err, /Invalid persistent profile|Refusing to use|reserved/i);
        }

        // Open with relative --profile path, verify it resolved under cfgDir, then navigate again WITHOUT --profile
        // and verify sessionStorage + back-history prove the persistent session was reused without relaunching!
        const rOpenProf = await cliRun(['open', '--timeout', '10000', '--profile', './rel-prof', hostBase + '/auth'], undefined, cfgDir);
        assert.equal(rOpenProf.code, 0, rOpenProf.err);
        const relProfStat = await stat(join(cfgDir, 'rel-prof'));
        assert.ok(relProfStat.isDirectory(), 'Relative --profile ./rel-prof must resolve against CLI cwd');
        await cliRun(['eval', 'sessionStorage.setItem("reused_key", "alive-ok"); 1']);
        // Daemon-mode concurrent second session sharing the SAME persistent profile MUST be rejected!
        const rDupProf = await cliRun(['open', '-s', 'dup-sess', '--profile', './rel-prof', hostBase + '/auth'], undefined, cfgDir);
        assert.equal(rDupProf.code, 1);
        assert.match(rDupProf.err, /Persistent profile is already in use/);
        const rNavSame = await cliRun(['open', hostBase + '/']);
        assert.equal(rNavSame.code, 0, rNavSame.err);
        const rReused = await cliRun(['eval', 'sessionStorage.getItem("reused_key")']);
        assert.equal(rReused.code, 0, rReused.err);
        assert.equal(rReused.out.trim(), 'alive-ok', 'Subsequent open without --profile must reuse persistent session');
        const rBack = await cliRun(['back']);
        assert.equal(rBack.code, 0, rBack.err);
        const rBackUrl = await cliRun(['eval', 'location.pathname']);
        assert.equal(rBackUrl.out.trim(), '/auth');
        await cliRun(['forward']);
        await cliRun(['wait', '150']);

        // Verify config.json timeout (450ms) actually takes effect without explicit --timeout!
        const t0 = Date.now();
        const rCfgTo = await cliRun(['click', '#never-exists-cfg-timeout']);
        const elapsed = Date.now() - t0;
        assert.equal(rCfgTo.code, 1);
        assert.match(rCfgTo.err, /No element matched selector/);
        assert.ok(elapsed < 4000, `Expected config.json timeout (450ms) to trigger quickly, took ${elapsed}ms`);

        const rFrames = await cliRun(['frames']);
        assert.equal(rFrames.code, 0, rFrames.err);
        assert.match(rFrames.out, /\[cross-origin\]/);

        const rFramesJson = await cliRun(['--json', 'frames']);
        assert.equal(rFramesJson.code, 0, rFramesJson.err);
        const fj = JSON.parse(rFramesJson.out);
        assert.ok(Array.isArray(fj.frames) && fj.frames.some(f => f.crossOrigin));

        const rForceCli = await cliRun(['click', '--force', '#covered-btn']);
        assert.equal(rForceCli.code, 0, rForceCli.err);

        const rFrameEval = await cliRun(['eval', '--frame', 'WacFrame_Word_0', 'window.editorMarker']);
        assert.equal(rFrameEval.code, 0, rFrameEval.err);
        assert.equal(rFrameEval.out.trim(), 'cross-origin-ok');

        // PowerShell-proof eval: stdin (`eval -`), file (`eval --file`), leading `-` and `--`!
        const rStdin = await cliRun(['eval', '-'], '(() => {\n  const s = "quotes \\"and\\" $vars";\n  return s.length;\n})()');
        assert.equal(rStdin.code, 0, rStdin.err);
        assert.equal(rStdin.out.trim(), '18');

        const rFile = await cliRun(['eval', '--file', scriptPath]);
        assert.equal(rFile.code, 0, rFile.err);
        assert.equal(rFile.out.trim(), 'bom-ok:42');

        const rNeg = await cliRun(['eval', '-10 + 52']);
        assert.equal(rNeg.code, 0, rNeg.err);
        assert.equal(rNeg.out.trim(), '42');

        const rDblDash = await cliRun(['eval', '(() => { let n = 5; return --n; })()']);
        assert.equal(rDblDash.code, 0, rDblDash.err);
        assert.equal(rDblDash.out.trim(), '4');

        // Also test literal expression starting with `--` (e.g. unary decrement on a global)
        const rStartDbl = await cliRun(['eval', 'window.__n = 10; 1']);
        assert.equal(rStartDbl.code, 0, rStartDbl.err);
        const rLeadDbl = await cliRun(['eval', '--window.__n']);
        assert.equal(rLeadDbl.code, 0, rLeadDbl.err);
        assert.equal(rLeadDbl.out.trim(), '9');

        await cliRun(['close']);
      } finally {
        await cliRun(['daemon', 'stop']).catch(() => {});
        await rm(ddir, { recursive: true, force: true }).catch(() => {});
      }

      // 4. playwright-peer.js resolves peer dependencies from process.cwd() first, falls back, supports optional, and NEVER swallows transitive MODULE_NOT_FOUND!
      const fakeProj = await mkdtemp(join(tmpdir(), 'bw-peer-cwd-'));
      try {
        await mkdir(join(fakeProj, 'node_modules', 'bw-fake-peer'), { recursive: true });
        await mkdir(join(fakeProj, 'node_modules', 'bw-broken-peer'), { recursive: true });
        await writeFile(join(fakeProj, 'package.json'), '{"name":"fake-proj"}');
        await writeFile(join(fakeProj, 'node_modules', 'bw-fake-peer', 'package.json'), '{"name":"bw-fake-peer","main":"index.js"}');
        await writeFile(join(fakeProj, 'node_modules', 'bw-fake-peer', 'index.js'), 'module.exports = { resolvedFromCwd: true };');
        await writeFile(join(fakeProj, 'node_modules', 'bw-broken-peer', 'package.json'), '{"name":"bw-broken-peer","main":"index.js"}');
        await writeFile(join(fakeProj, 'node_modules', 'bw-broken-peer', 'index.js'), 'require("definitely-missing-transitive-dep-xyz");');
        const { loadPeer } = await import('../playwright-peer.js');
        const origCwd = process.cwd();
        try {
          process.chdir(fakeProj);
          const loaded = loadPeer('bw-fake-peer');
          assert.equal(loaded.resolvedFromCwd, true);
          assert.equal(loadPeer('bw-nonexistent-optional-peer-xyz', { optional: true }), undefined);
          assert.throws(() => loadPeer('bw-broken-peer', { optional: true }), /definitely-missing-transitive-dep-xyz/);
        } finally {
          process.chdir(origCwd);
        }
      } finally {
        await rm(fakeProj, { recursive: true, force: true }).catch(() => {});
      }
    } finally {
      await new Promise(r => hostSrv.close(r));
      await new Promise(r => oopifSrv.close(r));
      await rm(outDir, { recursive: true, force: true });
      await rm(profDir, { recursive: true, force: true }).catch(() => {});
      await rm(cfgDir, { recursive: true, force: true }).catch(() => {});
    }
  });

  it('exercises v0.5.0 fused action snapshots, smart stability under all 4 animation types, and zero-alloc CDP burst stress', async () => {
    const srv = createServer((req, res) => {
      const u = new URL(req.url, 'http://127.0.0.1');
      if (u.pathname === '/sticky-if') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end('<!doctype html><html><body style="margin:0"><button id="if-top-btn" onclick="window.parent.__hits.push(\'sticky-if-ok\')">Inside Top Iframe</button></body></html>');
        return;
      }
      if (u.pathname === '/nav-next') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end('<!doctype html><html><head><title>Nav Next</title></head><body><h1 id="arrived">Navigated OK</h1></body></html>');
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>v0.5.0 Speed &amp; Stability</title>
        <style>
          body { margin: 0; }
          #fixed-hdr { position: fixed; top: 0; left: 0; right: 0; height: 60px; background: #222; color: #fff; z-index: 50; }
          @keyframes slideIn { from { transform: translateX(180px); } to { transform: translateX(0px); } }
          .anim-kf { animation: slideIn 160ms linear forwards; }
          #tr-btn { transition: transform 160ms linear; transform: translateX(180px); }
          #tr-btn.go { transform: translateX(0px); }
          #raf-btn, #anc-wrap { position: relative; left: 0px; }
          #anc-wrap.slide { transition: transform 160ms linear; transform: translateX(120px); }
          #sib-box { height: 0px; transition: height 160ms linear; background: #eee; }
          #sib-box.grow { height: 90px; }
          #ov-box { height: 60px; overflow: auto; border: 1px solid #888; margin-top: 8px; }
        </style></head><body>
        <div id="fixed-hdr">Fixed Header</div>
        <div style="height:300px"></div>
        <iframe id="sticky-if" src="/sticky-if" style="display:block;width:300px;height:140px;border:0"></iframe>
        <h1>v0.5.0 Lab</h1>
        <input id="name-in" aria-label="Customer Name" value="">
        <button id="submit-btn" onclick="document.getElementById('out').textContent = 'Submitted: ' + document.getElementById('name-in').value">Submit Form</button>
        <select id="tier-sel" aria-label="Tier">
          <option value="free">Free</option>
          <option value="pro">Pro</option>
          <option value="ent">Enterprise</option>
        </select>
        <a id="nav-link" href="/nav-next">Go Next</a>
        <div id="out">Idle</div>
        <textarea id="burst-ta" aria-label="Burst Input"></textarea>

        <div id="ov-box">
          <div style="height:260px"></div>
          <button id="ov-force-btn" onclick="window.__hits.push('ov-force-ok')">Overflow Force</button>
        </div>

        <div style="margin-top:20px">
          <div><button id="kf-btn">KF Target</button></div>
          <div><button id="tr-btn">TR Target</button></div>
          <div><button id="raf-btn">RAF Target</button></div>
          <div><span id="anc-wrap" style="display:inline-block"><button id="anc-btn">Ancestor Anim Target</button></span></div>
          <div id="sib-box"></div>
          <div><button id="sib-btn">Sibling Push Target</button></div>
        </div>

        <div style="height:1600px"></div>
        <button id="far-btn" onclick="window.__hits.push('far')">Far Below Fold</button>

        <script>
          window.__hits = [];
          window.__done = { kf: false, tr: false, raf: false, anc: false, sib: false };
          const kf = document.getElementById('kf-btn');
          kf.addEventListener('animationend', () => { window.__done.kf = true; });
          kf.addEventListener('click', () => window.__hits.push({ kind: 'kf', settled: window.__done.kf }));
          window.startKf = () => { window.__done.kf = false; kf.classList.add('anim-kf'); };

          const tr = document.getElementById('tr-btn');
          tr.addEventListener('transitionend', () => { window.__done.tr = true; });
          tr.addEventListener('click', () => window.__hits.push({ kind: 'tr', settled: window.__done.tr }));
          window.startTr = () => { window.__done.tr = false; tr.getBoundingClientRect(); tr.classList.add('go'); };

          const rafBtn = document.getElementById('raf-btn');
          rafBtn.addEventListener('click', () => window.__hits.push({ kind: 'raf', settled: window.__done.raf }));
          window.startRaf = () => {
            window.__done.raf = false;
            let frames = 0;
            const step = () => {
              frames++;
              rafBtn.style.left = (frames * 12) + 'px';
              if (frames < 10) requestAnimationFrame(step);
              else window.__done.raf = true;
            };
            requestAnimationFrame(step);
          };

          const ancWrap = document.getElementById('anc-wrap');
          const ancBtn = document.getElementById('anc-btn');
          ancWrap.addEventListener('transitionend', () => { window.__done.anc = true; });
          ancBtn.addEventListener('click', () => window.__hits.push({ kind: 'anc', settled: window.__done.anc }));
          window.startAnc = () => { window.__done.anc = false; ancWrap.getBoundingClientRect(); ancWrap.classList.add('slide'); };

          const sibBox = document.getElementById('sib-box');
          const sibBtn = document.getElementById('sib-btn');
          sibBox.addEventListener('transitionend', () => { window.__done.sib = true; });
          sibBtn.addEventListener('click', () => window.__hits.push({ kind: 'sib', settled: window.__done.sib }));
          window.startSib = () => { window.__done.sib = false; sibBox.getBoundingClientRect(); sibBox.classList.add('grow'); };
        </script>
      </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const mcp = startMcp({}, ['--engine', 'chromium', '--timeout', '5000']);
    try {
      await mcp.rpc('initialize', { protocolVersion: '2025-11-25' });

      // 1. Invalid snapshot enum & interactive-without-snapshot rejected pre-dispatch
      const badSnap = await mcp.callTool('browser_open', { url: base, snapshot: 'invalid' });
      assert.equal(badSnap.isError, true);
      assert.match(badSnap.content[0].text, /Invalid tool argument: snapshot/);
      const badInter = await mcp.callTool('browser_click', { target: '#submit-btn', interactive: true });
      assert.equal(badInter.isError, true);
      assert.match(badInter.content[0].text, /interactive requires snapshot/);

      // 2. Fused browser_open({ snapshot: 'full' }) skips extra snapshot RTT & returns live @eN refs
      const openFused = JSON.parse((await mcp.callTool('browser_open', { url: base, snapshot: 'full' })).content[0].text);
      assert.equal(openFused.title, 'v0.5.0 Speed & Stability');
      assert.equal(openFused.snapshotIsDiff, false);
      assert.equal(openFused.snapshotChanged, true);
      assert.ok(openFused.refsCount >= 5);
      assert.match(openFused.snapshot, /button "Submit Form" \[ref=(e\d+)\]/);
      const submitRef = openFused.snapshot.match(/button "Submit Form" \[ref=(e\d+)\]/)?.[1];
      assert.ok(submitRef);

      // 3. Fused browser_fill({ snapshot: 'diff' }) returns delta containing updated value
      const fillFused = JSON.parse((await mcp.callTool('browser_fill', { target: '#name-in', value: 'Ada', snapshot: 'diff' })).content[0].text);
      assert.equal(fillFused.ok, true);
      assert.equal(fillFused.snapshotIsDiff, true);
      assert.equal(fillFused.snapshotChanged, true);
      assert.match(fillFused.snapshot, /Ada/);

      // 4. Fused browser_click using @ref from browser_open + diff snapshot
      const clickFused = JSON.parse((await mcp.callTool('browser_click', { target: '@' + submitRef, snapshot: 'diff' })).content[0].text);
      assert.equal(clickFused.ok, true);
      assert.equal(clickFused.snapshotIsDiff, true);
      assert.match(clickFused.snapshot, /Submitted: Ada/);

      // 5. Backward compatibility: browser_select without snapshot returns array, with snapshot returns object
      const selPlain = JSON.parse((await mcp.callTool('browser_select', { target: '#tier-sel', value: 'pro' })).content[0].text);
      assert.deepEqual(selPlain, ['pro']);
      const selFused = JSON.parse((await mcp.callTool('browser_select', { target: '#tier-sel', value: 'ent', snapshot: 'diff', interactive: true })).content[0].text);
      assert.deepEqual(selFused.selected, ['ent']);
      assert.equal(selFused.snapshotIsDiff, true);
      assert.match(selFused.snapshot, /Enterprise/);

      // 6. Fused steps inside browser_batch
      const batchRes = JSON.parse((await mcp.callTool('browser_batch', {
        steps: [
          { tool: 'browser_open', arguments: { url: base, snapshot: 'full' } },
          { tool: 'browser_fill', arguments: { target: '#name-in', value: 'BatchUser' } },
          { tool: 'browser_click', arguments: { target: '#submit-btn', snapshot: 'diff' } },
        ],
      })).content[0].text);
      assert.equal(batchRes.ok, true);
      assert.equal(batchRes.completed, 3);
      assert.match(batchRes.results[2].result.snapshot, /Submitted: BatchUser/);

      // 7. All 5 animation stability stress tests + same-origin iframe under fixed header + overflow force + far scroll
      await mcp.callTool('browser_eval', { expression: 'window.scrollTo(0, 300); 1' });
      assertActionOk(await mcp.callTool('browser_click', { target: 'iframe#sticky-if >> internal:control=enter-frame >> #if-top-btn' }));
      assertActionOk(await mcp.callTool('browser_click', { target: '#ov-force-btn', force: true }));

      await mcp.callTool('browser_eval', { expression: 'window.startKf()' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#kf-btn' }));

      await mcp.callTool('browser_eval', { expression: 'window.startTr()' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#tr-btn' }));

      await mcp.callTool('browser_eval', { expression: 'window.startRaf()' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#raf-btn' }));

      await mcp.callTool('browser_eval', { expression: 'window.startAnc()' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#anc-btn' }));

      await mcp.callTool('browser_eval', { expression: 'window.startSib()' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#sib-btn' }));

      assertActionOk(await mcp.callTool('browser_click', { target: '#far-btn' }));

      const hits = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__hits' })).content[0].text).value;
      assert.equal(hits.length, 8);
      assert.equal(hits[0], 'sticky-if-ok');
      assert.equal(hits[1], 'ov-force-ok');
      for (const item of hits.slice(2, 7)) {
        assert.equal(item.settled, true, `Click on ${item.kind} fired before animation settled!`);
      }
      assert.equal(hits[7], 'far');

      // 8. Zero-alloc CDP TX/RX burst stress: 200-char pipelined type
      const longMsg = 'The quick brown fox jumps over the lazy dog 0123456789! '.repeat(4).slice(0, 200);
      assertActionOk(await mcp.callTool('browser_type', { target: '#burst-ta', text: longMsg }));
      const gotVal = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("burst-ta").value' })).content[0].text).value;
      assert.equal(gotVal, longMsg);

      // 9. Fused snapshot on click triggering navigation recovers cleanly
      const navClick = await mcp.callTool('browser_click', { target: '#nav-link', snapshot: 'full' });
      assert.notEqual(navClick.isError, true, 'Fused snapshot across link navigation failed: ' + navClick.content[0].text);
      const navObj = JSON.parse(navClick.content[0].text);
      assert.equal(navObj.ok, true);
      assert.equal(typeof navObj.snapshot, 'string');

      await mcp.callTool('browser_close', {});
    } finally {
      await mcp.stop();
      await new Promise(r => srv.close(r));
    }
  });

  it('exercises v0.6.0 zero-rAF motion tracker, browser_route, browser_dialog, browser_upload, and annotated screenshots', async (t) => {
    const outDir = await mkdtemp(join(tmpdir(), 'bw-v060-out-'));
    const outsideDir = await mkdtemp(join(tmpdir(), 'bw-v060-outside-'));
    t.after(async () => {
      await rm(outDir, { recursive: true, force: true });
      await rm(outsideDir, { recursive: true, force: true });
    });
    const sampleFile = join(outDir, 'hello.txt');
    const outsideFile = join(outsideDir, 'secret.txt');
    await writeFile(sampleFile, 'bloodwright-v0.6.0-upload');
    await writeFile(outsideFile, 'do-not-read');

    let blockedHits = 0;
    const srv = createServer((req, res) => {
      if (req.url === '/tracker.js') {
        blockedHits++;
        res.writeHead(200, { 'content-type': 'application/javascript' });
        res.end('window.__trackerRan = true;');
        return;
      }
      if (req.url === '/api/data') {
        res.writeHead(200, { 'content-type': 'application/json' });
        res.end('{"source":"real"}');
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html' });
      res.end(`<!doctype html><html><head><title>v0.6.0 Suite</title></head><body>
        <div><button id="static-btn" onclick="window.__staticClicks=(window.__staticClicks||0)+1">Static</button></div>
        <div><button id="timeout-anim" style="position:relative;left:0" onclick="window.__toSettled=window.__toDone">Chained Timeout</button></div>
        <div><button id="alert-btn" onclick="alert('hi-alert'); window.__confirmRes=confirm('ok?'); window.__promptRes=prompt('who?','guest');">Dialogs</button></div>
        <div><input id="file-in" type="file" onchange="window.__uploaded=[...this.files].map(f=>f.name)"></div>
        <div id="api-out"></div>
        <script>
          window.__toDone = false;
          let step = 0;
          function moveTo() {
            step++;
            document.getElementById('timeout-anim').style.left = (step * 15) + 'px';
            if (step < 5) setTimeout(moveTo, 12);
            else window.__toDone = true;
          }
          window.__startChainedTimeout = () => { step = 0; window.__toDone = false; setTimeout(moveTo, 12); };
          window.__fetchApi = async () => {
            const r = await fetch('/api/data');
            const j = await r.json();
            document.getElementById('api-out').textContent = j.source + ':' + r.status;
          };
          window.__loadTracker = () => new Promise(resolve => {
            const s = document.createElement('script');
            s.src = '/tracker.js';
            s.onload = () => resolve('loaded');
            s.onerror = () => resolve('blocked');
            document.head.appendChild(s);
          });
        </script>
      </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--timeout', '5000']);
    try {
      await mcp.rpc('initialize', { protocolVersion: '2025-11-25' });
      const opened = await mcp.callTool('browser_open', { url: base + '/', snapshot: 'full' });
      assert.notEqual(opened.isError, true);

      // 1. Zero-global verification: motion tracker exposes ZERO properties on window
      const leaked = JSON.parse((await mcp.callTool('browser_eval', {
        expression: 'Reflect.ownKeys(window).filter(k => String(k).includes("__bw"))'
      })).content[0].text).value;
      assert.deepEqual(leaked, []);

      // 2. Fast static click + chained setTimeout(12ms) animation safety!
      assertActionOk(await mcp.callTool('browser_click', { target: '#static-btn' }));
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__staticClicks' })).content[0].text).value, 1);

      await mcp.callTool('browser_eval', { expression: 'window.__startChainedTimeout()' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#timeout-anim' }));
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__toSettled' })).content[0].text).value, true);

      // 3. browser_route: pure abort (Network.setBlockedURLs) + fulfill JSON mock + LIFO over blockAssets + CRLF/bounds security
      const crlfBad = await mcp.callTool('browser_route', {
        action: 'add', urlPattern: '*/api/*', mode: 'fulfill', contentType: 'text/plain\r\nX-Evil: 1', body: 'x'
      });
      assert.equal(crlfBad.isError, true);
      const idBad = await mcp.callTool('browser_route', { action: 'remove', id: 0 });
      assert.equal(idBad.isError, true);
      const stBad = await mcp.callTool('browser_route', { action: 'add', urlPattern: '*/x*', mode: 'fulfill', status: 999, body: 'x' });
      assert.equal(stBad.isError, true);

      const rAbort = JSON.parse((await mcp.callTool('browser_route', { action: 'add', urlPattern: '*tracker.js*', mode: 'abort', blockAssets: true })).content[0].text);
      assert.ok(rAbort.id >= 1);
      const rFulfill = JSON.parse((await mcp.callTool('browser_route', {
        action: 'add', urlPattern: '*/api/data*', mode: 'fulfill', status: 201,
        contentType: 'application/json', body: '{"source":"mocked"}'
      })).content[0].text);
      assert.equal(rFulfill.count, 2);

      // LIFO precedence: newer fulfill mock on *.png overrides blockAssets!
      await mcp.callTool('browser_route', {
        action: 'add', urlPattern: '*/mock-logo.png*', mode: 'fulfill', status: 200,
        contentType: 'text/plain', body: 'png-mock-ok'
      });
      const pngBody = JSON.parse((await mcp.callTool('browser_eval', {
        expression: '(async () => (await fetch("/mock-logo.png")).text())()'
      })).content[0].text).value;
      assert.equal(pngBody, 'png-mock-ok');

      const trRes = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__loadTracker()' })).content[0].text).value;
      assert.equal(trRes, 'blocked');
      assert.equal(blockedHits, 0);

      await mcp.callTool('browser_eval', { expression: 'window.__fetchApi()' });
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("api-out").textContent' })).content[0].text).value, 'mocked:201');

      const rClr = JSON.parse((await mcp.callTool('browser_route', { action: 'clear' })).content[0].text);
      assert.equal(rClr.count, 0);
      await mcp.callTool('browser_eval', { expression: 'window.__fetchApi()' });
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("api-out").textContent' })).content[0].text).value, 'real:200');

      // 4. browser_dialog: conflict check + configure accept + promptText, trigger alert/confirm/prompt, inspect ring buffer
      const dlgConflict = await mcp.callTool('browser_dialog', { reset: true, accept: true });
      assert.equal(dlgConflict.isError, true);
      const cfgDlg = JSON.parse((await mcp.callTool('browser_dialog', { action: 'configure', accept: true, promptText: 'Ada' })).content[0].text);
      assert.equal(cfgDlg.policy.custom, true);
      assert.equal(cfgDlg.policy.accept, true);
      assertActionOk(await mcp.callTool('browser_click', { target: '#alert-btn' }));
      const dlgRes = JSON.parse((await mcp.callTool('browser_eval', { expression: '({ c: window.__confirmRes, p: window.__promptRes })' })).content[0].text).value;
      assert.deepEqual(dlgRes, { c: true, p: 'Ada' });
      const dlgList = JSON.parse((await mcp.callTool('browser_dialog', { action: 'list', clear: true })).content[0].text);
      assert.equal(dlgList.count, 3);
      assert.deepEqual(dlgList.dialogs.map(d => [d.type, d.message]), [['alert', 'hi-alert'], ['confirm', 'ok?'], ['prompt', 'who?']]);
      const dlgAfter = JSON.parse((await mcp.callTool('browser_dialog', { action: 'list' })).content[0].text);
      assert.equal(dlgAfter.count, 0);

      // 5. browser_upload: allowed file works, empty clears, missing file does not leak host path, outside-dir & DOS device rejected
      const upOk = JSON.parse((await mcp.callTool('browser_upload', { target: '#file-in', files: [sampleFile] })).content[0].text);
      assert.equal(upOk.ok, true);
      assert.equal(upOk.files, 1);
      assert.deepEqual(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__uploaded' })).content[0].text).value, ['hello.txt']);
      const upClr = JSON.parse((await mcp.callTool('browser_upload', { target: '#file-in', files: [] })).content[0].text);
      assert.equal(upClr.ok, true);
      assert.equal(upClr.files, 0);
      const upMiss = await mcp.callTool('browser_upload', { target: '#file-in', files: [join(outDir, 'no-such-file.txt')] });
      assert.equal(upMiss.isError, true);
      assert.ok(!upMiss.content[0].text.includes(outDir), 'Missing upload error must not leak host directory');
      const upEsc = await mcp.callTool('browser_upload', { target: '#file-in', files: [outsideFile] });
      assert.equal(upEsc.isError, true);
      assert.match(upEsc.content[0].text, /MCP output directory/i);
      if (process.platform === 'win32') {
        const upDos = await mcp.callTool('browser_upload', { target: '#file-in', files: [join(outDir, 'con .txt')] });
        assert.equal(upDos.isError, true);
      }

      // 6. Set-of-Mark annotated screenshot (viewport + fullPage) + annotatedRefs metadata + zero DOM residue
      const shotPath = join(outDir, 'annotated.png');
      const shotRes = await mcp.callTool('browser_screenshot', { path: shotPath, annotate: true, fullPage: true });
      assert.notEqual(shotRes.isError, true);
      assert.match(shotRes.content[0].text, /Saved screenshot.*annotated \d+ refs/);
      const pngBytes = await readFile(shotPath);
      assert.deepEqual([...pngBytes.subarray(0, 8)], [137, 80, 78, 71, 13, 10, 26, 10]);
      const residue = JSON.parse((await mcp.callTool('browser_eval', { expression: 'Boolean(document.getElementById("__bw_som_overlay"))' })).content[0].text).value;
      assert.equal(residue, false);

      // 7. v0.7.0 regressions: O(1) allRoots cache invalidation on dynamic attachShadow, direct setHTMLUnsafe,
      //    cross-realm iframe attachShadow, O(N) label forSet parity, and <input> scroll zero-rAF verification.
      await mcp.callTool('browser_eval', { expression: `(() => {
        const l = document.createElement('label'); l.setAttribute('for', 'ext-lbl-btn'); l.textContent = 'External Label';
        const b = document.createElement('button'); b.id = 'ext-lbl-btn';
        document.body.append(l, b);
        const inp = document.createElement('input'); inp.id = 'narrow-in'; inp.style.width = '40px';
        document.body.append(inp);
        const host = document.createElement('div'); host.id = 'late-shadow-host';
        document.body.append(host);
        const sr = host.attachShadow({ mode: 'open' });
        sr.innerHTML = '<label for="sh-btn">Shadow Labeled</label><button id="sh-btn" onclick="window.__shClicked=true"></button>';
        if (typeof Element.prototype.setHTMLUnsafe === 'function') {
          const directHost = document.createElement('div'); directHost.id = 'direct-sethtml-host';
          document.body.append(directHost);
          directHost.setHTMLUnsafe('<template shadowrootmode="open"><button id="direct-decl-btn" onclick="window.__directDeclClicked=true">DirectDecl</button></template>');
        }
        const ifr = document.createElement('iframe');
        document.body.append(ifr);
        const xrHost = document.createElement('div'); xrHost.id = 'xr-host';
        document.body.append(xrHost);
        const xsr = ifr.contentWindow.Element.prototype.attachShadow.call(xrHost, { mode: 'open' });
        xsr.innerHTML = '<button id="xr-btn" onclick="window.__xrClicked=true">XR</button>';
        const nativeRaf = window.requestAnimationFrame;
        window.__rafCount = 0;
        window.requestAnimationFrame = function(cb) { window.__rafCount++; return nativeRaf.call(window, cb); };
      })()` });
      const snapV7 = parseSnap(await mcp.callTool('browser_snapshot', {})).snapshot;
      assert.match(snapV7, /button "External Label"/);
      assert.match(snapV7, /button "Shadow Labeled"/);
      assertActionOk(await mcp.callTool('browser_click', { target: '#sh-btn' }));
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__shClicked' })).content[0].text).value, true);
      assertActionOk(await mcp.callTool('browser_click', { target: '#xr-btn' }));
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__xrClicked' })).content[0].text).value, true);
      const hasDirectShadow = JSON.parse((await mcp.callTool('browser_eval', { expression: 'Boolean(document.getElementById("direct-sethtml-host")?.shadowRoot)' })).content[0].text).value;
      if (hasDirectShadow) {
        assertActionOk(await mcp.callTool('browser_click', { target: '#direct-decl-btn' }));
        assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__directDeclClicked' })).content[0].text).value, true);
      }
      // Typing long string in narrow <input> triggers internal scroll WITHOUT tripping 2-rAF wait on #static-btn
      await mcp.callTool('browser_type', { target: '#narrow-in', text: 'abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz' });
      await mcp.callTool('browser_eval', { expression: 'window.__rafCount = 0' });
      assertActionOk(await mcp.callTool('browser_click', { target: '#static-btn' }));
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__staticClicks' })).content[0].text).value, 2);
      assert.equal(JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__rafCount' })).content[0].text).value, 0);

      await mcp.callTool('browser_close', {});
    } finally {
      await mcp.stop();
      await new Promise(r => srv.close(r));
    }
  });

  it('exercises v0.9.0 multi-threaded daemon, shared Chrome host pool, cross-slot profile locking, MutationObserver wait & docStyleFlags ARIA parity', async () => {
    const outDir = await mkdtemp(join(tmpdir(), 'bw-v090-out-'));
    const ddir = await mkdtemp(join(tmpdir(), 'bw-v090-daemon-'));
    const profDir = await mkdtemp(join(tmpdir(), 'bw-v090-prof-'));
    const srv = createServer((req, res) => {
      const u = new URL(req.url, 'http://127.0.0.1');
      if (u.pathname === '/parallel') {
        const id = u.searchParams.get('id') || '0';
        const delayMs = Number(u.searchParams.get('delay') || '0');
        setTimeout(() => {
          res.writeHead(200, {
            'content-type': 'text/html; charset=utf-8',
            'set-cookie': `sess_id=${id}; Path=/`,
          });
          res.end(`<!doctype html><html><head><title>Parallel ${id}</title></head><body>
            <h1 id="hdr">Worker ${id}</h1>
            <script>
              const prev = localStorage.getItem('bw_iso') || 'none';
              localStorage.setItem('bw_iso', ${JSON.stringify(id)});
              window.__iso = { id: ${JSON.stringify(id)}, prev, cookie: document.cookie };
            </script>
          </body></html>`);
        }, delayMs);
        return;
      }
      if (u.pathname === '/dynamic') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end(`<!doctype html><html><head><title>Dynamic Wait & ARIA</title>
          <style>
            .css-hidden { display: none; }
            .vis-hidden { visibility: hidden; }
            .cv-box { content-visibility: auto; }
            .var-hidden { display: var(--h); }
          </style>
        </head><body style="--h: none">
          <div class="dup">A</div><div class="dup">B</div>
          <div id="css-hid" class="css-hidden"><button>Secret CSS Button</button></div>
          <div id="vis-hid" class="vis-hidden"><button>Secret Vis Button</button></div>
          <div id="var-hid" class="var-hidden"><button>Secret Var Button</button></div>
          <div id="inline-hid" style="display:none"><button>Secret Inline Button</button></div>
          <div id="attr-hid" hidden><button>Secret Attr Button</button></div>
          <datalist id="dl-hid"><option value="Secret Datalist Opt">Secret Datalist Opt</option></datalist>
          <svg width="20" height="20"><style>.svg-css-secret { fill: red; }</style><g display="none"><text>Secret SVG Text</text></g></svg>
          <div id="cv-wrap" class="cv-box"><button id="cv-btn">CV Visible</button></div>
          <button id="dis-btn" disabled>Disabled Action</button>
          <div id="toggle-box" style="display:none">Revealed Box</div>
          <div id="mount"></div>
          <script>
            setTimeout(() => {
              const el = document.createElement('div');
              el.id = 'late-node';
              el.textContent = 'Mounted Fast';
              document.getElementById('mount').appendChild(el);
            }, 50);
            setTimeout(() => {
              document.getElementById('toggle-box').style.display = 'block';
            }, 60);
          </script>
        </body></html>`);
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end('<!doctype html><title>Home</title><h1>Home</h1>');
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const runEnv = {
      ...process.env,
      BLOODWRIGHT_DAEMON_DIR: ddir,
      ...(process.env.BLOODWRIGHT_TEST_CHROME ? { BLOODWRIGHT_BROWSER_PATH: process.env.BLOODWRIGHT_TEST_CHROME } : {}),
    };
    const cliRun = (args, stdinData) => new Promise((res, rej) => {
      const c = spawn(nativeBin, args, { env: runEnv, stdio: ['pipe', 'pipe', 'pipe'] });
      const o = [], e = [];
      c.stdout.on('data', d => o.push(d));
      c.stderr.on('data', d => e.push(d));
      c.on('error', rej);
      c.on('close', code => res({ code, out: Buffer.concat(o).toString(), err: Buffer.concat(e).toString() }));
      if (stdinData !== undefined) c.stdin.end(stdinData);
      else c.stdin.end();
    });

    try {
      const stStart = await cliRun(['daemon', 'start']);
      assert.equal(stStart.code, 0, stStart.err);

      // 1. 5 parallel sessions on ONE daemon with 250ms server delay each:
      //    Serialized would take >= 1250ms; true multi-threaded concurrency finishes much faster
      //    AND preserves strict BrowserContext cookie/localStorage isolation across p1..p5!
      const ids = ['p1', 'p2', 'p3', 'p4', 'p5'];
      const t0 = performance.now();
      const openRes = await Promise.all(ids.map(id => {
        const steps = JSON.stringify([
          { method: 'open', params: { url: `${base}/parallel?id=${id}&delay=250`, engine: 'chromium' } },
          { method: 'eval', params: { expression: 'window.__iso' } },
          { method: 'text', params: { target: '#hdr' } },
        ]);
        return cliRun(['--session', id, '--json', 'run', '-'], steps);
      }));
      const wallMs = performance.now() - t0;
      for (let i = 0; i < ids.length; i++) {
        assert.equal(openRes[i].code, 0, `Session ${ids[i]} failed: ${openRes[i].err || openRes[i].out}`);
        const parsed = JSON.parse(openRes[i].out);
        assert.equal(parsed.ok, true);
        assert.equal(parsed.completed, 3);
        const iso = parsed.results[1].result.value;
        assert.equal(iso.id, ids[i]);
        assert.equal(iso.prev, 'none', `BrowserContext leaked localStorage into ${ids[i]}`);
        assert.equal(iso.cookie, `sess_id=${ids[i]}`, `BrowserContext leaked cookie into ${ids[i]}`);
        assert.equal(parsed.results[2].result.text, `Worker ${ids[i]}`);
      }
      assert.ok(wallMs < 1150 || process.env.CI, `Expected 5x250ms parallel daemon sessions to execute concurrently, took ${wallMs.toFixed(1)}ms`);

      // listSessions reports all 5 open sessions accurately
      const listed = await cliRun(['--json', 'sessions']);
      assert.equal(listed.code, 0, listed.err);
      const sessArr = JSON.parse(listed.out);
      for (const id of ids) assert.ok(sessArr.includes(id), `Missing ${id} in ${JSON.stringify(sessArr)}`);

      // Batch cross-session mismatch is cleanly rejected
      const badBatch = await cliRun(['--session', 'p1', '--json', 'run', '-'], JSON.stringify([
        { method: 'text', params: { session: 'p2', target: '#hdr' } },
      ]));
      assert.notEqual(badBatch.code, 0);
      assert.match(badBatch.err + badBatch.out, /does not match batch session/);

      // Close all 5 sessions concurrently; listSessions becomes empty
      const closes = await Promise.all(ids.map(id => cliRun(['--session', id, 'close'])));
      for (const c of closes) assert.equal(c.code, 0, c.err);
      const afterClose = JSON.parse((await cliRun(['--json', 'sessions'])).out);
      assert.deepEqual(afterClose, []);

      // 2. Cross-slot persistent profile collision guard on multi-threaded daemon!
      const pOpen1 = await cliRun(['--session', 'prof1', 'open', `${base}/`, '--engine', 'chromium', '--profile', profDir]);
      assert.equal(pOpen1.code, 0, pOpen1.err);
      const pOpen2 = await cliRun(['--session', 'prof2', 'open', `${base}/`, '--engine', 'chromium', '--profile', profDir]);
      assert.notEqual(pOpen2.code, 0, 'Second concurrent session sharing persistent profile must be rejected');
      assert.match(pOpen2.err + pOpen2.out, /Persistent profile is already in use by active session 'prof1'/);
      assert.equal((await cliRun(['--session', 'prof1', 'close'])).code, 0);
      const pOpen2After = await cliRun(['--session', 'prof2', 'open', `${base}/`, '--engine', 'chromium', '--profile', profDir]);
      assert.equal(pOpen2After.code, 0, pOpen2After.err);
      assert.equal((await cliRun(['--session', 'prof2', 'close'])).code, 0);

      // 3. MutationObserver wait (dynamic insertion + CSS visibility toggle + strict multi-match error) & docStyleFlags ARIA parity
      const dynSteps = JSON.stringify([
        { method: 'open', params: { url: `${base}/dynamic`, engine: 'chromium' } },
        { method: 'wait', params: { target: '#late-node', timeout: 3000 } },
        { method: 'text', params: { target: '#late-node' } },
        { method: 'wait', params: { target: '#toggle-box', timeout: 3000 } },
        { method: 'snapshot', params: {} },
      ]);
      const dynRun = await cliRun(['--session', 'dyn', '--json', 'run', '-'], dynSteps);
      assert.equal(dynRun.code, 0, dynRun.err || dynRun.out);
      const dynJson = JSON.parse(dynRun.out);
      assert.equal(dynJson.ok, true);
      assert.equal(dynJson.results[2].result.text, 'Mounted Fast');
      const dynSnap = dynJson.results[4].result.text;
      assert.ok(!dynSnap.includes('Secret CSS Button'), 'CSS display:none must stay hidden');
      assert.ok(!dynSnap.includes('Secret Vis Button'), 'CSS visibility:hidden must stay hidden');
      assert.ok(!dynSnap.includes('Secret Var Button'), 'CSS var(--h) display:none must stay hidden');
      assert.ok(!dynSnap.includes('Secret Inline Button'), 'Inline display:none must stay hidden');
      assert.ok(!dynSnap.includes('Secret Attr Button'), 'hidden attr must stay hidden');
      assert.ok(!dynSnap.includes('Secret Datalist Opt'), 'UA-hidden datalist option must stay hidden');
      assert.ok(!dynSnap.includes('svg-css-secret'), 'SVG lowercase <style> must stay hidden');
      assert.ok(!dynSnap.includes('Secret SVG Text'), 'SVG display=none must stay hidden');
      assert.match(dynSnap, /button "CV Visible"/);
      assert.match(dynSnap, /button "Disabled Action" \[ref=e\d+\] \[disabled\]/);

      // Short timeout wait (<= 200ms) must preserve diagnostic selector error instead of raw CDP timeout
      const shortWait = await cliRun(['--session', 'dyn', 'wait', '#never-exists-short', '--timeout', '120']);
      assert.notEqual(shortWait.code, 0);
      assert.match(shortWait.err + shortWait.out, /No element matched selector "#never-exists-short"/);

      // Strict multi-match selector in MutationObserver wait must fail promptly with strict error
      const tStrict = performance.now();
      const strictWait = await cliRun(['--session', 'dyn', 'wait', '.dup', '--timeout', '4000']);
      const strictMs = performance.now() - tStrict;
      assert.notEqual(strictWait.code, 0);
      assert.match(strictWait.err + strictWait.out, /matched multiple elements|Strict mode/i);
      assert.ok(strictMs < 2000, `Strict mode violation in wait should fail immediately, took ${strictMs.toFixed(0)}ms`);

      assert.equal((await cliRun(['--session', 'dyn', 'close'])).code, 0);
    } finally {
      await cliRun(['daemon', 'stop']).catch(() => {});
      await new Promise(r => srv.close(r));
      await rm(ddir, { recursive: true, force: true }).catch(() => {});
      await rm(profDir, { recursive: true, force: true }).catch(() => {});
      await rm(outDir, { recursive: true, force: true }).catch(() => {});
    }
  });

  it('exercises v0.10.0 SWAR JSON/Base64 edge cases, --keep-warm / BLOODWRIGHT_KEEP_ALIVE_MS reuse & idle reap, and fast close', async () => {
    const srv = createServer((req, res) => {
      if (req.url === '/large') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end(`<!doctype html><html><head><title>SWAR &amp; KeepWarm</title></head><body>
          <h1>SWAR JSON &amp; Base64</h1>
          <div id="box" style="width:200px;height:120px;background:linear-gradient(135deg,#e11d48,#3b82f6)">Box</div>
        </body></html>`);
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end('<!doctype html><html><head><title>FastClose</title></head><body><main><h1>OK</h1></main></body></html>');
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const ddir = await mkdtemp(join(tmpdir(), 'bw-v0100-ka-'));
    const shotDir = await mkdtemp(join(tmpdir(), 'bw-v0100-shot-'));
    const makeEnv = (extra = {}) => ({
      ...process.env,
      BLOODWRIGHT_DAEMON_DIR: ddir,
      ...(process.env.BLOODWRIGHT_TEST_CHROME ? { BLOODWRIGHT_BROWSER_PATH: process.env.BLOODWRIGHT_TEST_CHROME } : {}),
      ...extra,
    });
    const cliRun = (args, extraEnv = {}, stdinData) => new Promise((res, rej) => {
      const c = spawn(nativeBin, args, { env: makeEnv(extraEnv), stdio: ['pipe', 'pipe', 'pipe'] });
      const o = [], e = [];
      c.stdout.on('data', d => o.push(d));
      c.stderr.on('data', d => e.push(d));
      c.on('error', rej);
      c.on('close', code => res({ code, out: Buffer.concat(o).toString(), err: Buffer.concat(e).toString() }));
      if (stdinData !== undefined) c.stdin.end(stdinData);
      else c.stdin.end();
    });

    try {
      // 1. Start daemon with --keep-warm + short BLOODWRIGHT_KEEP_ALIVE_MS=1500 so we test BOTH reuse and idle reaping!
      assert.equal((await cliRun(['daemon', 'start', '--keep-warm'], { BLOODWRIGHT_KEEP_ALIVE_MS: '1500' })).code, 0);

      // 2. Open page, exercise SWAR 64-bit JSON scanner/serializer at every alignment offset (0..7)
      //    with quotes, backslashes, control chars, UTF-8 multibyte, and a >64 KiB string!
      assert.equal((await cliRun(['open', `${base}/large`, '--engine', 'chromium'])).code, 0);

      const swarExpr = `(() => {
        const samples = [];
        for (let off = 0; off < 16; off++) {
          const pad = 'a'.repeat(off);
          samples.push(pad + '"' + pad + '\\\\' + pad + '\\n\\r\\t\\b\\f\\u0000\\u0001\\u001f' + 'é日本語🚀' + pad);
        }
        samples.push('0123456789abcdef'.repeat(4500)); // 72 KiB clean ASCII (hits SWAR 8-byte fast path hard)
        samples.push('x'.repeat(1000) + '"' + 'y'.repeat(1000) + '\\\\' + 'z'.repeat(1000));
        return samples;
      })()`;
      const swarRes = await cliRun(['--json', 'eval', swarExpr]);
      assert.equal(swarRes.code, 0, swarRes.err);
      const swarVals = JSON.parse(swarRes.out).value;
      assert.equal(swarVals.length, 18);
      for (let off = 0; off < 16; off++) {
        const pad = 'a'.repeat(off);
        const expected = pad + '"' + pad + '\\' + pad + '\n\r\t\b\f\x00\x01\x1f' + 'é日本語🚀' + pad;
        assert.equal(swarVals[off], expected, `SWAR JSON mismatch at offset ${off}`);
      }
      assert.equal(swarVals[16].length, 72000);
      assert.equal(swarVals[16], '0123456789abcdef'.repeat(4500));
      assert.equal(swarVals[17], 'x'.repeat(1000) + '"' + 'y'.repeat(1000) + '\\' + 'z'.repeat(1000));

      // 3. Verify 4-char unrolled Base64 decoder produces valid PNG file on screenshot
      const shotPath = join(shotDir, 'swar-b64.png');
      const shotRes = await cliRun(['screenshot', shotPath]);
      assert.equal(shotRes.code, 0, shotRes.err);
      const pngBytes = await readFile(shotPath);
      assert.ok(pngBytes.length > 500, 'PNG screenshot too small');
      assert.deepEqual([...pngBytes.subarray(0, 8)], [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a], 'Invalid PNG magic after 4-char Base64 decode');

      // 4. Close session (shared host stays alive for 1500ms!), then immediately re-open and verify warm reuse + isolation
      assert.equal((await cliRun(['eval', 'localStorage.setItem("ka", "leaked")'])).code, 0);
      assert.equal((await cliRun(['close'])).code, 0);
      const tWarm = performance.now();
      assert.equal((await cliRun(['open', `${base}/large`, '--engine', 'chromium'])).code, 0);
      const warmOpenMs = performance.now() - tWarm;
      const isoCheck = await cliRun(['--json', 'eval', 'localStorage.getItem("ka")']);
      assert.equal(isoCheck.code, 0);
      assert.equal(JSON.parse(isoCheck.out).value, null, 'Reused keep-warm host must isolate BrowserContext storage');
      assert.ok(warmOpenMs < 1500, `Expected warm keep-alive open, took ${warmOpenMs.toFixed(1)}ms`);
      assert.equal((await cliRun(['close'])).code, 0);

      // 5. Wait past keep_alive_ms (1500ms) so daemon idle tick reaps the idle shared host, then confirm a fresh open still works cleanly!
      await new Promise(r => setTimeout(r, 1800));
      assert.equal((await cliRun(['open', `${base}/`, '--engine', 'chromium'])).code, 0);
      assert.equal((await cliRun(['text', 'h1'])).out.trim(), 'OK');
      assert.equal((await cliRun(['close'])).code, 0);

      // 6. Reject invalid --keep-warm on non-daemon/non-mcp commands
      const badKw = await cliRun(['open', `${base}/`, '--keep-warm']);
      assert.notEqual(badKw.code, 0);
      assert.match(badKw.err, /--keep-warm/);
    } finally {
      await cliRun(['daemon', 'stop']).catch(() => {});
      await new Promise(r => srv.close(r));
      await rm(ddir, { recursive: true, force: true }).catch(() => {});
      await rm(shotDir, { recursive: true, force: true }).catch(() => {});
    }
  });

  it('exercises v0.11.0 2-slot --keep-warm standby reuse, pending_browser_ctx 5-parallel isolation, and async profile cleanup', async () => {
    const srv = createServer((req, res) => {
      const u = new URL(req.url, 'http://127.0.0.1');
      const id = u.searchParams.get('id') || 'main';
      res.writeHead(200, {
        'content-type': 'text/html; charset=utf-8',
        'set-cookie': `bw_tok=${id}; Path=/`,
      });
      res.end(`<!doctype html><html><head><title>Tab ${id}</title></head><body>
        <h1 id="h">Page ${id}</h1>
        <script>
          const prev = localStorage.getItem('who');
          localStorage.setItem('who', ${JSON.stringify(id)});
          window.__check = { id: ${JSON.stringify(id)}, prev, cookie: document.cookie };
        </script>
      </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const ddir = await mkdtemp(join(tmpdir(), 'bw-v0110-kw-'));
    const makeEnv = () => ({
      ...process.env,
      BLOODWRIGHT_DAEMON_DIR: ddir,
      ...(process.env.BLOODWRIGHT_TEST_CHROME ? { BLOODWRIGHT_BROWSER_PATH: process.env.BLOODWRIGHT_TEST_CHROME } : {}),
    });
    const cliRun = (args, stdinData) => new Promise((res, rej) => {
      const c = spawn(nativeBin, args, { env: makeEnv(), stdio: ['pipe', 'pipe', 'pipe'] });
      const o = [], e = [];
      c.stdout.on('data', d => o.push(d));
      c.stderr.on('data', d => e.push(d));
      c.on('error', rej);
      c.on('close', code => res({ code, out: Buffer.concat(o).toString(), err: Buffer.concat(e).toString() }));
      if (stdinData !== undefined) c.stdin.end(stdinData);
      else c.stdin.end();
    });

    try {
      assert.equal((await cliRun(['daemon', 'start', '--keep-warm'])).code, 0);

      // 1. Sequential warm standby reuse (3 consecutive open/eval/close cycles with 80ms gap for 2-slot standby)
      for (let r = 0; r < 3; r++) {
        if (r > 0) await new Promise(x => setTimeout(x, 80));
        const steps = JSON.stringify([
          { method: 'open', params: { url: `${base}/?id=seq${r}`, engine: 'chromium' } },
          { method: 'eval', params: { expression: 'window.__check' } },
          { method: 'close', params: {} },
        ]);
        const res = await cliRun(['--session', 'seq', '--json', 'run', '-'], steps);
        assert.equal(res.code, 0, res.err || res.out);
        const j = JSON.parse(res.out);
        assert.equal(j.ok, true);
        assert.equal(j.results[1].result.value.id, `seq${r}`);
        assert.equal(j.results[1].result.value.prev, null, 'Standby session must not leak localStorage');
        assert.equal(j.results[1].result.value.cookie, `bw_tok=seq${r}`);
      }

      // 2. 5 concurrent parallel sessions on --keep-warm (exercises pending_browser_ctx guard against cross-context target bleed!)
      await new Promise(x => setTimeout(x, 80));
      const ids = ['k0', 'k1', 'k2', 'k3', 'k4'];
      const par = await Promise.all(ids.map(id => cliRun(['--session', id, '--json', 'run', '-'], JSON.stringify([
        { method: 'open', params: { url: `${base}/?id=${id}`, engine: 'chromium' } },
        { method: 'eval', params: { expression: 'window.__check' } },
        { method: 'text', params: { target: '#h' } },
        { method: 'close', params: {} },
      ]))));
      for (let i = 0; i < ids.length; i++) {
        assert.equal(par[i].code, 0, `Parallel keep-warm session ${ids[i]} failed: ${par[i].err || par[i].out}`);
        const j = JSON.parse(par[i].out);
        assert.equal(j.ok, true, `Parallel session ${ids[i]} step failed: ${par[i].out}`);
        assert.equal(j.completed, 4);
        assert.equal(j.results[1].result.value.id, ids[i]);
        assert.equal(j.results[1].result.value.prev, null);
        assert.equal(j.results[1].result.value.cookie, `bw_tok=${ids[i]}`);
        assert.equal(j.results[2].result.text, `Page ${ids[i]}`);
      }

      // 3. Stop daemon and verify async ephemeral profile cleanup drained with ZERO leftover profile dirs!
      assert.equal((await cliRun(['daemon', 'stop'])).code, 0);
      const profRoot = join(ddir, 'profiles');
      const leftover = await readdir(profRoot).catch(() => []);
      assert.deepEqual(leftover, [], `Expected 0 leftover profile dirs after daemon stop, found: ${JSON.stringify(leftover)}`);
    } finally {
      await cliRun(['daemon', 'stop']).catch(() => {});
      await new Promise(r => srv.close(r));
      await rm(ddir, { recursive: true, force: true }).catch(() => {});
    }
  });

  it('exercises v0.12.0 T3 feedback fixes: batch image blocks, sticky interactive diff, unified envelopes, arg hints, workspace file:// URLs, and shared-session cdpUrl attach + auto discovery', async () => {
    const outDir = await mkdtemp(join(tmpdir(), 'bw-v0120-out-'));
    const srv = createServer((req, res) => {
      if (req.url === '/page2') {
        res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
        res.end('<!doctype html><html><head><title>Second Page</title></head><body><h1>Page Two</h1><p>Lots of non-interactive text</p><button id="p2-btn">Continue</button></body></html>');
        return;
      }
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(`<!doctype html><html><head><title>v0.12.0 Interactive</title></head><body>
        <h1>Welcome Banner</h1>
        <p>Paragraph one of static copy.</p>
        <p>Paragraph two of static copy.</p>
        <div id="status">idle</div>
        <button id="toggle-btn" onclick="this.textContent='Activated'; document.getElementById('status').textContent='done'">Activate</button>
        <a id="go-p2" href="/page2" style="display:none">Go P2</a>
      </body></html>`);
    });
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    const base = `http://127.0.0.1:${srv.address().port}`;
    const qaHtml = join(outDir, 'qa_board.html');
    await writeFile(qaHtml, '<!doctype html><html><head><title>Local QA Board</title></head><body><h1>QA Board Ready</h1><button id="ok">Pass</button></body></html>');
    const portFile = join(outDir, 'DevToolsActivePort');

    let extBrowser;
    try {
      const mcp = startMcp({
        BLOODWRIGHT_MCP_OUTPUT_DIR: outDir,
        BLOODWRIGHT_DEVTOOLS_PORT_FILE: portFile,
      }, ['--engine', 'chromium', '--timeout', '5000']);
      try {
        await mcp.rpc('initialize', { protocolVersion: '2025-11-25' });

        // 1. Argument error hints (selector -> target, allowed arguments, enum values, batch step fields)
        const selClickErr = await mcp.callTool('browser_click', { selector: '#toggle-btn' });
        assert.equal(selClickErr.isError, true);
        assert.match(selClickErr.content[0].text, /Invalid tool argument: selector.*did you mean "target"\?.*Allowed arguments:/);
        const selTextErr = await mcp.callTool('browser_text', { selector: '#status' });
        assert.equal(selTextErr.isError, true);
        assert.match(selTextErr.content[0].text, /Invalid tool argument: selector.*did you mean "target"\?/);
        const badBatchField = await mcp.callTool('browser_batch', {
          steps: [{ tool: 'browser_tabs', args: {} }],
        });
        assert.equal(badBatchField.isError, true);
        assert.match(badBatchField.content[0].text, /did you mean "arguments"\?/);

        // 2. Sticky interactive: true across snapshot: "diff" (does NOT dump full DOM or renumber @e1 -> @e3!)
        const opened = JSON.parse((await mcp.callTool('browser_open', {
          url: base + '/', snapshot: 'full', interactive: true,
        })).content[0].text);
        assert.equal(opened.interactive, true);
        assert.equal(opened.refsCount, 1);
        assert.match(opened.snapshot, /button "Activate" \[ref=e1\]/);
        assert.ok(!opened.snapshot.includes('Paragraph one'), 'Interactive snapshot must omit static paragraphs');

        const clickedDiff = JSON.parse((await mcp.callTool('browser_click', {
          target: '@e1', snapshot: 'diff',
        })).content[0].text);
        assert.equal(clickedDiff.ok, true);
        assert.equal(clickedDiff.url, base + '/');
        assert.equal(clickedDiff.title, 'v0.12.0 Interactive');
        assert.equal(clickedDiff.interactive, true, 'snapshot: "diff" must inherit prior interactive: true');
        assert.equal(clickedDiff.snapshotIsDiff, true);
        assert.equal(clickedDiff.refsCount, 1);
        assert.match(clickedDiff.snapshot, /\+ - button "Activated" \[ref=e1\]/);
        assert.ok(!clickedDiff.snapshot.includes('Paragraph one'), 'Diff must NOT dump full non-interactive DOM');

        // 3. Consistent JSON envelopes: browser_click without snapshot returns {ok, url}, and browser_snapshot(diff:true) after navigation returns JSON with url/title/snapshotIsDiff:false!
        const plainClick = assertActionOk(await mcp.callTool('browser_click', { target: '@e1' }));
        assert.equal(plainClick.url, base + '/');

        // Trigger navigation to /page2 via JS so browser_snapshot({ diff: true }) runs post-navigation
        await mcp.callTool('browser_eval', { expression: 'window.location.href = "/page2"; 1' });
        await mcp.callTool('browser_wait', { target: '#p2-btn' });
        const postNavSnap = parseSnap(await mcp.callTool('browser_snapshot', { diff: true }));
        assert.equal(postNavSnap.url, base + '/page2');
        assert.equal(postNavSnap.title, 'Second Page');
        assert.equal(postNavSnap.snapshotIsDiff, false, 'Post-navigation diff falls back to full snapshot and reports snapshotIsDiff: false');
        assert.equal(postNavSnap.interactive, true, 'Post-navigation diff preserves interactive mode');
        assert.match(postNavSnap.snapshot, /button "Continue" \[ref=e1\]/);
        assert.ok(!postNavSnap.snapshot.includes('Lots of non-interactive text'));

        // 4. browser_screenshot without path inside browser_batch emits an MCP image content block instead of raw base64 inside text!
        const batchShot = await mcp.callTool('browser_batch', {
          steps: [
            { tool: 'browser_screenshot', arguments: {} },
            { tool: 'browser_snapshot', arguments: {} },
          ],
        });
        assert.equal(batchShot.isError, undefined, batchShot.content[0].text);
        assert.equal(batchShot.content.length, 2, 'Expected [text, image] content blocks for inline screenshot in batch');
        assert.equal(batchShot.content[0].type, 'text');
        assert.ok(batchShot.content[0].text.length < 4096, `Batch JSON text should stay tiny, got ${batchShot.content[0].text.length} bytes`);
        assert.equal(batchShot.content[1].type, 'image');
        assert.equal(batchShot.content[1].mimeType, 'image/png');
        assert.deepEqual(Buffer.from(batchShot.content[1].data, 'base64').subarray(0, 8), PNG_SIG);
        const batchBody = JSON.parse(batchShot.content[0].text);
        assert.equal(batchBody.ok, true);
        assert.equal(batchBody.results[0].result.imageContentIndex, 1);
        assert.equal(batchBody.results[0].result.mimeType, 'image/png');
        assert.equal(batchBody.results[0].result.base64, undefined, 'Raw base64 must NOT appear in batch JSON text');
        assert.ok(batchBody.results[0].result.bytes > 100);
        // Batch browser_snapshot also uses normalized MCP envelope
        assert.equal(batchBody.results[1].result.url, base + '/page2');
        assert.equal(typeof batchBody.results[1].result.snapshot, 'string');
        assert.equal(typeof batchBody.results[1].result.snapshotIsDiff, 'boolean');

        // 5. Workspace-contained file:// URL works for local QA assets, while out-of-workspace file:// is still blocked!
        const localFileUrl = pathToFileURL(qaHtml).href;
        const localOpen = JSON.parse((await mcp.callTool('browser_open', {
          url: localFileUrl, snapshot: 'full',
        })).content[0].text);
        assert.equal(localOpen.title, 'Local QA Board');
        assert.match(localOpen.snapshot, /QA Board Ready/);
        const outsideFileReject = await mcp.callTool('browser_open', { url: 'file:///etc/passwd' });
        assert.equal(outsideFileReject.isError, true);
        assert.match(outsideFileReject.content[0].text, /URL scheme not allowed.*MCP output directory/);

        await mcp.callTool('browser_close', {});

        // 6. Shared signed-in session over cdpUrl + cdpUrl: "auto" discovery (uses default BrowserContext, preserves existing tabs!)
        extBrowser = await launchBrowser({
          engine: 'chromium',
          executablePath: process.env.BLOODWRIGHT_TEST_CHROME,
          headless: true,
        });
        const ep = new URL(extBrowser.endpoint);
        await writeFile(portFile, `${ep.port}\n${ep.pathname}\n`);

        // Seed a "signed-in" cookie & existing tab in the external browser via explicit cdpUrl
        const seedOpen = JSON.parse((await mcp.callTool('browser_open', {
          session: 'seed', url: base + '/', cdpUrl: extBrowser.endpoint,
        })).content[0].text);
        assert.equal(seedOpen.title, 'v0.12.0 Interactive');
        await mcp.callTool('browser_eval', {
          session: 'seed',
          expression: 'document.cookie = "steam_auth=signed_in_ok; path=/"; localStorage.setItem("acct", "partner42"); 1',
        });
        await mcp.callTool('browser_close', { session: 'seed' });

        // Now attach a NEW session using cdpUrl: "auto" — must share the signed-in cookie & localStorage AND not clobber the existing tab!
        const autoOpen = JSON.parse((await mcp.callTool('browser_open', {
          session: 'attached', url: base + '/page2', cdpUrl: 'auto',
        })).content[0].text);
        assert.equal(autoOpen.title, 'Second Page');
        const sharedState = JSON.parse((await mcp.callTool('browser_eval', {
          session: 'attached',
          expression: '({ cookie: document.cookie, acct: localStorage.getItem("acct") })',
        })).content[0].text).value;
        assert.match(sharedState.cookie, /steam_auth=signed_in_ok/, 'External cdpUrl attach must share default BrowserContext cookies!');
        assert.equal(sharedState.acct, 'partner42', 'External cdpUrl attach must share default BrowserContext localStorage!');

        // Existing tab from seed must still be intact alongside our new tab
        const attachedTabs = JSON.parse((await mcp.callTool('browser_tabs', { session: 'attached' })).content[0].text).tabs;
        assert.ok(attachedTabs.some(t => t.url === base + '/'), 'Attaching via cdpUrl must preserve existing user tabs');
        assert.ok(attachedTabs.some(t => t.url === base + '/page2'), 'New attached tab must be present');

        await mcp.callTool('browser_close', { session: 'attached' });
      } finally {
        await mcp.stop();
      }
    } finally {
      if (extBrowser) await extBrowser.close().catch(() => {});
      await new Promise(r => srv.close(r));
      await rm(outDir, { recursive: true, force: true }).catch(() => {});
    }
  });
});
