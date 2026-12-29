import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { mkdir, mkdtemp, readFile, rm, stat } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { describe, it } from 'node:test';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const execFileAsync = promisify(execFile);
const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(here, '..', '..', '..');
const nativeBin = process.platform === 'win32'
  ? join(repoRoot, 'driver', 'bloodwright.exe')
  : join(repoRoot, 'driver', 'bloodwright');

const PNG_SIG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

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
      assert.equal(listed.result.tools.length, 20);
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
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium']);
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

      const snap1 = await mcp.callTool('browser_snapshot', {});
      assert.match(snap1.content[0].text, /RootWebArea "Parity Fixture"/);
      assert.match(snap1.content[0].text, /button "Submit Order" \[ref=e\d+\]/);

      const diffSame = await mcp.callTool('browser_snapshot', { diff: true });
      assert.equal(diffSame.content[0].text, '(no changes)');

      // 3. Fill via @ref, select via CSS, reject disabled option, click via Playwright selectors
      const nameRef = snap1.content[0].text.match(/textbox "Full Name"[^\n]*\[ref=(e\d+)\]/)?.[1];
      assert.ok(nameRef, 'Full Name textbox ref found');
      assert.equal((await mcp.callTool('browser_fill', { target: '@' + nameRef, value: 'Ada' })).content[0].text, 'OK');

      const selOk = await mcp.callTool('browser_select', { target: '#plan', value: 'pro' });
      assert.deepEqual(JSON.parse(selOk.content[0].text), ['pro']);
      const selDisabled = await mcp.callTool('browser_select', { target: '#plan', value: 'legacy' });
      assert.equal(selDisabled.isError, true);

      // Playwright selector parity: >> chaining + :has-text + role= + text= + xpath=
      assert.equal((await mcp.callTool('browser_click', { target: '#panel >> button:has-text("Submit Order")' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'clicked:Ada:pro');

      assert.equal((await mcp.callTool('browser_click', { target: 'role=button[name="Save Draft"]' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'saved');

      assert.equal((await mcp.callTool('browser_hover', { target: 'text="Hover Me"' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'hovered');

      // Occluded button rejected & strict multi-match rejected
      const occ = await mcp.callTool('browser_click', { target: '#obscured-btn' });
      assert.equal(occ.isError, true);
      assert.match(occ.content[0].text, /obscures/i);

      const dup = await mcp.callTool('browser_text', { target: '.dup' });
      assert.equal(dup.isError, true);
      assert.match(dup.content[0].text, /multiple elements/i);

      // 4. Snapshot diff after mutation
      const diffChanged = await mcp.callTool('browser_snapshot', { diff: true });
      assert.match(diffChanged.content[0].text, /^\+/m);

      // 5. Type (pipelined key events + emoji) & press chords
      assert.equal((await mcp.callTool('browser_type', { target: '#typer', text: 'Hi!😀' })).content[0].text, 'OK');
      const typedVal = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("typer").value' })).content[0].text).value;
      assert.equal(typedVal, 'Hi!😀');
      const keysLog = JSON.parse((await mcp.callTool('browser_eval', { expression: 'window.__keys' })).content[0].text).value;
      assert.equal(keysLog.length, 4);
      assert.equal(keysLog[0].code, 'KeyH');
      assert.equal(keysLog[2].code, 'Digit1');

      assert.equal((await mcp.callTool('browser_press', { target: '#typer', key: 'Control+a' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_press', { key: 'Backspace' })).content[0].text, 'OK');
      const afterBs = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("typer").value' })).content[0].text).value;
      assert.equal(afterBs, '');

      // 6. JS dialog auto-dismiss does not hang
      assert.equal((await mcp.callTool('browser_click', { target: 'xpath=//button[@id="dialog-btn"]' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: '#out' })).content[0].text, 'after-alert');

      // 7. Wait for delayed element + wait ms
      assert.equal((await mcp.callTool('browser_click', { target: '#delay-btn' })).content[0].text, 'OK');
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
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium']);
    try {
      await mcp.rpc('initialize', { protocolVersion: '2024-11-05' });
      await mcp.callTool('browser_open', { url: base + '/' });

      // 1. NBSP-only paragraph matches JS snapshot.js (no stray "\u00a0")
      const snap = await mcp.callTool('browser_snapshot', {});
      assert.doesNotMatch(snap.content[0].text, /\\u00a0|\u00a0/);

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
      assert.equal((await mcp.callTool('browser_text', { target: 'role=button[name="save changes"]' })).content[0].text, 'Save Changes');
      assert.equal((await mcp.callTool('browser_click', { target: 'role=radio[name="Option One"]' })).content[0].text, 'OK');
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
});
