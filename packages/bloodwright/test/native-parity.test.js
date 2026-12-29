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
      assert.equal(listed.result.tools.length, 23);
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
    const mcp = startMcp({ BLOODWRIGHT_MCP_OUTPUT_DIR: outDir }, ['--engine', 'chromium', '--timeout', '1500']);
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
      assert.equal((await mcp.callTool('browser_text', { target: 'role=button[name="save changes"i]' })).content[0].text, 'Save Changes');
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
      assert.equal(i1.result.serverInfo.version, '0.4.0');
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
      assert.equal((await mcp.callTool('browser_click', { target: '#sh-btn' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_click', { target: 'data-testid=sh-cta' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_click', { target: 'role=button[name="Shadow Click"]' })).content[0].text, 'OK');

      // 4. Same-origin iframe: ARIA snapshot includes child iframe + click via @ref AND enter-frame
      const snap = await mcp.callTool('browser_snapshot', {});
      assert.match(snap.content[0].text, /button "Iframe Action" \[ref=e\d+\]/);
      const ifRef = snap.content[0].text.match(/button "Iframe Action" \[ref=(e\d+)\]/)?.[1];
      assert.ok(ifRef, 'Child iframe button ref present in snapshot');
      assert.equal((await mcp.callTool('browser_click', { target: '@' + ifRef })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_click', { target: 'iframe#child >> internal:control=enter-frame >> #if-btn' })).content[0].text, 'OK');

      // 5. Sticky header scroll-into-view (block: 'center') click
      assert.equal((await mcp.callTool('browser_click', { target: '#below-fold' })).content[0].text, 'OK');

      // 6. Exact Playwright role=, regex text=, data-testid=, id=, :visible
      assert.equal((await mcp.callTool('browser_click', { target: 'role=button[name="Save"]' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: 'role=button[name="save"i]' })).content[0].text, 'Save');
      assert.equal((await mcp.callTool('browser_click', { target: 'role=button[name=/save\\s+as/i]' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_wait', { target: 'role=checkbox[checked=true]' })).content[0].text, 'OK');
      const badRole = await mcp.callTool('browser_click', { target: 'role=button[name="Save" exact=true]' });
      assert.equal(badRole.isError, true);
      assert.equal((await mcp.callTool('browser_click', { target: 'data-testid=hero-cta' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: 'id=cta-btn' })).content[0].text, 'Launch Now');
      assert.equal((await mcp.callTool('browser_click', { target: '.vis-btn:visible' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_text', { target: 'text=/Launch\\s+Now/i' })).content[0].text, 'Launch Now');

      // 7. Transient overlay auto-wait vs permanently obscured timeout
      await mcp.callTool('browser_eval', {
        expression: 'setTimeout(() => document.getElementById("transient-cover").remove(), 140)',
      });
      assert.equal((await mcp.callTool('browser_click', { target: '#transient-btn' })).content[0].text, 'OK');
      const permOcc = await mcp.callTool('browser_click', { target: '#perm-btn' });
      assert.equal(permOcc.isError, true);
      assert.match(permOcc.content[0].text, /obscures/i);

      // 8. Fill: readonly auto-wait, date/color/range/number, number rejection, empty clear
      await mcp.callTool('browser_eval', {
        expression: 'setTimeout(() => { document.getElementById("ro-in").readOnly = false; }, 120)',
      });
      assert.equal((await mcp.callTool('browser_fill', { target: '#ro-in', value: 'unlocked' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_fill', { target: '#date-in', value: '2026-12-29' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_fill', { target: '#color-in', value: '#ff3366' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_fill', { target: '#range-in', value: '75' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_fill', { target: '#num-in', value: '42.5' })).content[0].text, 'OK');
      const badNum = await mcp.callTool('browser_fill', { target: '#num-in', value: 'not-a-num' });
      assert.equal(badNum.isError, true);
      assert.equal((await mcp.callTool('browser_fill', { target: '#clr-in', value: '' })).content[0].text, 'OK');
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
      assert.equal((await mcp.callTool('browser_type', { target: '#tab-ta', text: 'a\tb' })).content[0].text, 'OK');
      const taVal = JSON.parse((await mcp.callTool('browser_eval', { expression: 'document.getElementById("tab-ta").value' })).content[0].text).value;
      assert.equal(taVal, 'a\tb');
      assert.equal((await mcp.callTool('browser_press', { target: '#code-in', key: 'KeyA' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_press', { target: '#code-in', key: 'Shift+KeyA' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_press', { target: '#code-in', key: 'Digit5' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_press', { target: '#code-in', key: 'Shift+Digit1' })).content[0].text, 'OK');
      assert.equal((await mcp.callTool('browser_press', { target: '#code-in', key: 'Numpad1' })).content[0].text, 'OK');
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
        assert.equal(init.result.serverInfo.version, '0.4.0');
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
        c.on('exit', code => res({ code, out: Buffer.concat(o).toString(), err: Buffer.concat(e).toString() }));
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
});
