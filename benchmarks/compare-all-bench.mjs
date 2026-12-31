#!/usr/bin/env node
// @ts-nocheck
// Apples-to-Apples Head-to-Head Benchmark:
//   Playwright (@playwright/mcp, playwright-api, @playwright/test)
//   vs Thimorrow/bloodwright (v0.2.0 b9b3926: named MCP, browser_step, two-context reuse + adaptive/ack runner)
//   vs raihankhan-rk/bloodwright (v0.6.1 23b7043: cold/warm/batch MCP, default & --share-browser runner)
//   vs reyjakai/bloodwright v0.12.0 (native cold/warm/batch MCP, isolated/--share-browser/--in-process/--daemon runner)

import assert from 'node:assert/strict';
import { execFile, spawn } from 'node:child_process';
import { existsSync } from 'node:fs';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { parseArgs, promisify } from 'node:util';
import { fixturePage, fixtures as upstreamFixtures } from './cli-mcp-fixtures.mjs';

const execFileAsync = promisify(execFile);
const root = fileURLToPath(new URL('../', import.meta.url));
const isWin = process.platform === 'win32';

const { values: opts } = parseArgs({
  options: {
    runs: { type: 'string', default: '3' },
    suite: { type: 'string', default: 'all' }, // mcp | runner | all
    chrome: { type: 'string' },
    deps: { type: 'string', default: join(tmpdir(), 'bw-bench-deps') },
    thimorrow: { type: 'string', default: join(tmpdir(), 'bw-thimorrow') },
    node24: { type: 'string', default: isWin ? join(tmpdir(), 'node24', 'node.exe') : process.execPath },
    upstream: { type: 'string', default: join(tmpdir(), isWin ? 'bloodwright-audit' : 'bw-upstream', 'packages', 'bloodwright', 'cli.js') },
    native: { type: 'string', default: join(root, 'driver', isWin ? 'bloodwright.exe' : 'bloodwright') },
    output: { type: 'string' },
  },
});

const RUNS = Math.max(1, Number(opts.runs) || 3);
const CHROME = opts.chrome || process.env.BLOODWRIGHT_TEST_CHROME || process.env.BLOODWRIGHT_BROWSER_PATH;
if (!CHROME || !existsSync(CHROME)) {
  console.error('Pass --chrome <path> or set BLOODWRIGHT_TEST_CHROME');
  process.exit(1);
}

const median = arr => {
  const s = [...arr].sort((a, b) => a - b);
  const m = Math.floor(s.length / 2);
  return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2;
};

// ============================================================================
// Fixture HTTP Server (Dashboard, Store, 500-Row Enterprise Table, Runner E2E App)
// ============================================================================

function buildEnterpriseTableHtml() {
  const rows = [];
  const regions = ['us-east', 'us-west', 'eu-central', 'ap-south'];
  for (let i = 1; i <= 500; i++) {
    const id = `svc-${String(i).padStart(4, '0')}`;
    rows.push(`<tr data-id="${id}"><th>${id}</th><td>${regions[i % 4]}</td><td>${10 + (i * 13) % 240}ms</td><td><button id="ent-edit-${i}">Edit ${id}</button></td></tr>`);
  }
  return `<!doctype html><html lang="en"><meta charset="utf-8"><title>Enterprise Fleet (500)</title><link rel="icon" href="data:,">
<body><main><h1>Enterprise Fleet (500)</h1>
  <label>Search fleet <input id="ent-search" type="search"></label>
  <p role="status" id="ent-count">500 rows</p>
  <table><thead><tr><th>Service</th><th>Region</th><th>p99</th><th>Action</th></tr></thead>
  <tbody id="ent-body">${rows.join('')}</tbody></table>
  <section id="ent-modal" hidden>
    <label>Change ticket <input id="ent-note" type="text"></label>
    <button id="ent-save">Commit change</button>
  </section>
  <p role="status" id="ent-result"></p>
</main><script>
  const g = id => document.getElementById(id);
  const tb = g('ent-body');
  g('ent-search').oninput = e => {
    const q = e.target.value.toLowerCase(); let n = 0;
    for (const tr of tb.rows) { const ok = tr.dataset.id.includes(q); tr.hidden = !ok; if (ok) n++; }
    g('ent-count').textContent = n + ' rows';
  };
  g('ent-edit-420').onclick = () => { g('ent-modal').hidden = false; };
  g('ent-save').onclick = () => {
    const note = g('ent-note').value;
    g('ent-modal').hidden = true;
    g('ent-result').textContent = 'Committed: ' + note;
    fetch('/enterprise', { method: 'POST', body: JSON.stringify({ note }), keepalive: true });
  };
</script></body></html>`;
}

function buildRunnerAppHtml() {
  return `<!doctype html><html lang="en"><meta charset="utf-8"><title>Taskboard E2E App</title><link rel="icon" href="data:,">
<body>
  <main>
    <h1>Taskboard</h1>
    <form id="add-form">
      <label>Task title <input id="task-input" placeholder="Enter task"></label>
      <select id="prio"><option value="low">Low</option><option value="high">High</option></select>
      <button id="add-btn" type="submit">Add Task</button>
    </form>
    <input id="filter" placeholder="Filter tasks">
    <ul id="list"></ul>
    <p id="summary">0 tasks (0 done)</p>
    <button id="save-local" type="button">Persist</button>
    <p id="saved-state">unsaved</p>
  </main>
  <script>
    const g = id => document.getElementById(id);
    const items = [];
    function render() {
      const q = g('filter').value.toLowerCase();
      const ul = g('list');
      ul.innerHTML = '';
      let done = 0;
      for (const it of items) {
        if (it.done) done++;
        if (q && !it.title.toLowerCase().includes(q)) continue;
        const li = document.createElement('li');
        const cb = document.createElement('input');
        cb.type = 'checkbox'; cb.checked = it.done;
        cb.setAttribute('aria-label', 'Done ' + it.title);
        cb.onchange = () => { it.done = cb.checked; render(); };
        const span = document.createElement('span');
        span.textContent = it.title + ' [' + it.prio + ']';
        li.append(cb, span);
        ul.append(li);
      }
      g('summary').textContent = items.length + ' tasks (' + done + ' done)';
    }
    g('add-form').onsubmit = e => {
      e.preventDefault();
      const title = g('task-input').value.trim();
      if (!title) return;
      items.push({ title, prio: g('prio').value, done: false });
      g('task-input').value = '';
      render();
    };
    g('filter').oninput = render;
    g('save-local').onclick = () => {
      localStorage.setItem('bw_tasks', JSON.stringify(items));
      g('saved-state').textContent = 'saved:' + items.length;
    };
    const existing = localStorage.getItem('bw_tasks');
    if (existing) g('saved-state').textContent = 'restored:' + JSON.parse(existing).length;
  </script>
</body></html>`;
}

async function startFixtureServer() {
  const posts = new Map();
  const entHtml = buildEnterpriseTableHtml();
  const appHtml = buildRunnerAppHtml();
  const srv = createServer((req, res) => {
    const u = new URL(req.url, 'http://127.0.0.1');
    if (req.method === 'POST') {
      const chunks = [];
      req.on('data', d => chunks.push(d));
      req.on('end', () => {
        posts.set(u.pathname, Buffer.concat(chunks).toString('utf8'));
        res.writeHead(200, { 'content-type': 'application/json' });
        res.end('{"ok":true}');
      });
      return;
    }
    if (u.pathname === '/dashboard') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(fixturePage(upstreamFixtures.dashboard));
      return;
    }
    if (u.pathname === '/store') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(fixturePage(upstreamFixtures.store));
      return;
    }
    if (u.pathname === '/enterprise') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(entHtml);
      return;
    }
    if (u.pathname === '/app') {
      res.writeHead(200, { 'content-type': 'text/html; charset=utf-8' });
      res.end(appHtml);
      return;
    }
    res.writeHead(404); res.end('not found');
  });
  await new Promise(r => srv.listen(0, '127.0.0.1', r));
  const base = `http://127.0.0.1:${srv.address().port}`;
  return {
    base,
    clearPosts: () => posts.clear(),
    getPost: p => posts.get(p),
    close: () => new Promise(r => srv.close(r)),
  };
}

// ============================================================================
// MCP Stdio Client Helper
// ============================================================================

class McpClient {
  constructor(cmd, args, env) {
    this.child = spawn(cmd, args, { stdio: ['pipe', 'pipe', 'pipe'], env });
    this.rl = createInterface({ input: this.child.stdout });
    this.pending = new Map();
    this.nextId = 1;
    this.stderr = '';
    this.child.stderr.on('data', d => { this.stderr += d.toString(); });
    this.rl.on('line', line => {
      if (!line.trim()) return;
      let msg;
      try { msg = JSON.parse(line); } catch { return; }
      if (msg.id !== undefined && this.pending.has(msg.id)) {
        const p = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        clearTimeout(p.timer);
        if (msg.error) p.reject(new Error(`RPC ${msg.error.code}: ${msg.error.message}`));
        else p.resolve(msg.result);
      }
    });
    this.child.once('exit', code => {
      for (const p of this.pending.values()) {
        clearTimeout(p.timer);
        p.reject(new Error(`MCP exited (${code}): ${this.stderr.slice(-300)}`));
      }
      this.pending.clear();
    });
  }
  rpc(method, params = {}) {
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`MCP timeout on ${method}: ${this.stderr.slice(-300)}`));
      }, 30_000);
      this.pending.set(id, { resolve, reject, timer });
      this.child.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n');
    });
  }
  notify(method, params = {}) {
    this.child.stdin.write(JSON.stringify({ jsonrpc: '2.0', method, params }) + '\n');
  }
  async call(name, args = {}) {
    const r = await this.rpc('tools/call', { name, arguments: args });
    if (r?.isError) throw new Error(`Tool ${name} error: ${r.content?.[0]?.text}`);
    return r?.content?.[0]?.text ?? '';
  }
  async stop() {
    this.rl.close();
    try { this.child.stdin.end(); } catch {}
    await Promise.race([
      new Promise(r => this.child.once('exit', r)),
      delay(3000).then(() => { try { this.child.kill('SIGKILL'); } catch {} }),
    ]);
  }
}

const NOTE_60 = 'deploy-v040-arena-warm-pool-batch-zero-regression-verified-ok';

function extractRef(snapshotText, needle) {
  for (const line of snapshotText.split('\n')) {
    if (line.includes(needle)) {
      const m = /\[ref=(e\d+(?:-\d+)?)\]/.exec(line) || /"ref":"(e\d+(?:-\d+)?)"/.exec(line);
      if (m) return m[1];
    }
  }
  return null;
}

function extractThimorrowRef(jsonText, role, namePart) {
  const data = JSON.parse(jsonText);
  const els = data.elements || data.observation?.page?.elements || [];
  const hit = els.find(e => (!role || e.role === role) && (!namePart || (e.name || '').includes(namePart)));
  return hit?.ref ?? null;
}

// ============================================================================
// Suite 1: MCP / Agent Real-Task Arms
// ============================================================================

async function runBwStyleMcpTask(cmd, args, env, base, task, warmDelayMs = 0) {
  const mcp = new McpClient(cmd, args, env);
  try {
    await mcp.rpc('initialize', { protocolVersion: '2025-11-25', capabilities: {}, clientInfo: { name: 'bench', version: '1.0' } });
    mcp.notify('notifications/initialized');
    if (warmDelayMs > 0) await delay(warmDelayMs);

    const t0 = performance.now();
    if (task === 'dashboard') {
      await mcp.call('browser_open', { url: base + '/dashboard', engine: 'chromium' });
      const s1 = await mcp.call('browser_snapshot', {});
      assert.ok(s1.includes('Northstar'));
      await mcp.call('browser_fill', { target: '#search', value: 'Northstar' });
      await mcp.call('browser_click', { target: '#edit-northstar' });
      await mcp.call('browser_click', { target: '#resolve' });
      await mcp.call('browser_click', { target: '#save-ticket' });
      const s2 = await mcp.call('browser_snapshot', { diff: true });
      assert.ok(s2.length > 0);
    } else if (task === 'store') {
      await mcp.call('browser_open', { url: base + '/store', engine: 'chromium' });
      const s1 = await mcp.call('browser_snapshot', {});
      assert.ok(s1.includes('Lantern'));
      await mcp.call('browser_click', { target: '#category-camping' });
      await mcp.call('browser_click', { target: '#add-lantern' });
      await mcp.call('browser_click', { target: '#add-mug' });
      await mcp.call('browser_click', { target: '#open-cart' });
      await mcp.call('browser_fill', { target: '#customer', value: 'Ada Example' });
      await mcp.call('browser_fill', { target: '#email', value: 'ada@example.test' });
      await mcp.call('browser_fill', { target: '#address', value: '10 Pine Street' });
      await mcp.call('browser_click', { target: '#place-order' });
      const s2 = await mcp.call('browser_snapshot', { diff: true });
      assert.ok(s2.includes('Order confirmed for Ada Example'));
    } else if (task === 'enterprise') {
      await mcp.call('browser_open', { url: base + '/enterprise', engine: 'chromium' });
      const s1 = await mcp.call('browser_snapshot', {});
      assert.ok(s1.includes('svc-0420'));
      await mcp.call('browser_fill', { target: '#ent-search', value: 'svc-0420' });
      await mcp.call('browser_click', { target: '#ent-edit-420' });
      await mcp.call('browser_type', { target: '#ent-note', text: NOTE_60 });
      await mcp.call('browser_click', { target: '#ent-save' });
      const txt = await mcp.call('browser_text', { target: '#ent-result' });
      assert.ok(txt.includes(NOTE_60));
    } else if (task === 'warm-loop') {
      await mcp.call('browser_open', { url: base + '/dashboard', engine: 'chromium' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_fill', { target: '#search', value: 'Northstar' });
      await mcp.call('browser_click', { target: '#edit-northstar' });
      await mcp.call('browser_click', { target: '#resolve' });
      await mcp.call('browser_click', { target: '#save-ticket' });
      await mcp.call('browser_open', { url: base + '/store', engine: 'chromium' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_click', { target: '#category-camping' });
      await mcp.call('browser_click', { target: '#add-lantern' });
      await mcp.call('browser_click', { target: '#open-cart' });
      await mcp.call('browser_fill', { target: '#customer', value: 'Ada Example' });
      await mcp.call('browser_fill', { target: '#email', value: 'ada@example.test' });
      await mcp.call('browser_fill', { target: '#address', value: '10 Pine Street' });
      await mcp.call('browser_click', { target: '#place-order' });
      await mcp.call('browser_open', { url: base + '/enterprise', engine: 'chromium' });
      await mcp.call('browser_fill', { target: '#ent-search', value: 'svc-0420' });
      await mcp.call('browser_click', { target: '#ent-edit-420' });
      await mcp.call('browser_fill', { target: '#ent-note', value: NOTE_60 });
      await mcp.call('browser_click', { target: '#ent-save' });
      const txt = await mcp.call('browser_text', { target: '#ent-result' });
      assert.ok(txt.includes(NOTE_60));
    }
    const elapsed = performance.now() - t0;
    await mcp.call('browser_close', {}).catch(() => {});
    return elapsed;
  } finally {
    await mcp.stop();
  }
}

async function runRaihankhanBatchTask(env, base, task, warm = false) {
  const args = warm
    ? [opts.upstream, 'mcp', '--engine', 'chromium', '--warm']
    : [opts.upstream, 'mcp', '--engine', 'chromium'];
  const mcp = new McpClient(process.execPath, args, env);
  try {
    await mcp.rpc('initialize', { protocolVersion: '2025-03-26', capabilities: {}, clientInfo: { name: 'bench', version: '1.0' } });
    mcp.notify('notifications/initialized');
    if (warm) await delay(800);

    const t0 = performance.now();
    let steps;
    let finalSnapshot = 'diff';
    if (task === 'dashboard') {
      steps = [
        { action: 'open', url: base + '/dashboard', engine: 'chromium', snapshot: 'full' },
        { action: 'fill', target: '#search', value: 'Northstar' },
        { action: 'click', target: '#edit-northstar' },
        { action: 'click', target: '#resolve' },
        { action: 'click', target: '#save-ticket' },
      ];
    } else if (task === 'store') {
      steps = [
        { action: 'open', url: base + '/store', engine: 'chromium', snapshot: 'full' },
        { action: 'click', target: '#category-camping' },
        { action: 'click', target: '#add-lantern' },
        { action: 'click', target: '#add-mug' },
        { action: 'click', target: '#open-cart' },
        { action: 'fill', target: '#customer', value: 'Ada Example' },
        { action: 'fill', target: '#email', value: 'ada@example.test' },
        { action: 'fill', target: '#address', value: '10 Pine Street' },
        { action: 'click', target: '#place-order' },
      ];
    } else if (task === 'enterprise') {
      steps = [
        { action: 'open', url: base + '/enterprise', engine: 'chromium', snapshot: 'full' },
        { action: 'fill', target: '#ent-search', value: 'svc-0420' },
        { action: 'click', target: '#ent-edit-420' },
        { action: 'type', target: '#ent-note', text: NOTE_60 },
        { action: 'click', target: '#ent-save' },
      ];
      finalSnapshot = null;
    } else {
      steps = [
        { action: 'open', url: base + '/dashboard', engine: 'chromium', snapshot: 'full' },
        { action: 'fill', target: '#search', value: 'Northstar' },
        { action: 'click', target: '#edit-northstar' },
        { action: 'click', target: '#resolve' },
        { action: 'click', target: '#save-ticket' },
        { action: 'open', url: base + '/store', engine: 'chromium', snapshot: 'full' },
        { action: 'click', target: '#category-camping' },
        { action: 'click', target: '#add-lantern' },
        { action: 'click', target: '#open-cart' },
        { action: 'fill', target: '#customer', value: 'Ada Example' },
        { action: 'fill', target: '#email', value: 'ada@example.test' },
        { action: 'fill', target: '#address', value: '10 Pine Street' },
        { action: 'click', target: '#place-order' },
        { action: 'open', url: base + '/enterprise', engine: 'chromium' },
        { action: 'fill', target: '#ent-search', value: 'svc-0420' },
        { action: 'click', target: '#ent-edit-420' },
        { action: 'fill', target: '#ent-note', value: NOTE_60 },
        { action: 'click', target: '#ent-save' },
      ];
      finalSnapshot = null;
    }
    const batchArgs = finalSnapshot ? { steps, snapshot: finalSnapshot } : { steps };
    const raw = await mcp.call('browser_batch', batchArgs);
    const res = JSON.parse(raw);
    assert.ok(!res.error, raw);
    if (!finalSnapshot) {
      const txt = await mcp.call('browser_text', { target: '#ent-result' });
      assert.ok(txt.includes(NOTE_60));
    }
    const elapsed = performance.now() - t0;
    await mcp.call('browser_close', {}).catch(() => {});
    return elapsed;
  } finally {
    await mcp.stop();
  }
}

async function runOursBatchTask(env, base, task) {
  const mcp = new McpClient(opts.native, ['mcp', '--engine', 'chromium', '--warm'], env);
  try {
    await mcp.rpc('initialize', { protocolVersion: '2025-11-25', capabilities: {}, clientInfo: { name: 'bench', version: '1.0' } });
    mcp.notify('notifications/initialized');
    await delay(800); // standby Chromium pre-warmed

    const t0 = performance.now();
    let steps;
    if (task === 'dashboard') {
      steps = [
        { tool: 'browser_open', arguments: { url: base + '/dashboard', engine: 'chromium', snapshot: 'full' } },
        { tool: 'browser_fill', arguments: { target: '#search', value: 'Northstar' } },
        { tool: 'browser_click', arguments: { target: '#edit-northstar' } },
        { tool: 'browser_click', arguments: { target: '#resolve' } },
        { tool: 'browser_click', arguments: { target: '#save-ticket', snapshot: 'diff' } },
      ];
    } else if (task === 'store') {
      steps = [
        { tool: 'browser_open', arguments: { url: base + '/store', engine: 'chromium', snapshot: 'full' } },
        { tool: 'browser_click', arguments: { target: '#category-camping' } },
        { tool: 'browser_click', arguments: { target: '#add-lantern' } },
        { tool: 'browser_click', arguments: { target: '#add-mug' } },
        { tool: 'browser_click', arguments: { target: '#open-cart' } },
        { tool: 'browser_fill', arguments: { target: '#customer', value: 'Ada Example' } },
        { tool: 'browser_fill', arguments: { target: '#email', value: 'ada@example.test' } },
        { tool: 'browser_fill', arguments: { target: '#address', value: '10 Pine Street' } },
        { tool: 'browser_click', arguments: { target: '#place-order', snapshot: 'diff' } },
      ];
    } else if (task === 'enterprise') {
      steps = [
        { tool: 'browser_open', arguments: { url: base + '/enterprise', engine: 'chromium', snapshot: 'full' } },
        { tool: 'browser_fill', arguments: { target: '#ent-search', value: 'svc-0420' } },
        { tool: 'browser_click', arguments: { target: '#ent-edit-420' } },
        { tool: 'browser_type', arguments: { target: '#ent-note', text: NOTE_60 } },
        { tool: 'browser_click', arguments: { target: '#ent-save' } },
        { tool: 'browser_text', arguments: { target: '#ent-result' } },
      ];
    } else {
      steps = [
        { tool: 'browser_open', arguments: { url: base + '/dashboard', engine: 'chromium', snapshot: 'full' } },
        { tool: 'browser_fill', arguments: { target: '#search', value: 'Northstar' } },
        { tool: 'browser_click', arguments: { target: '#edit-northstar' } },
        { tool: 'browser_click', arguments: { target: '#resolve' } },
        { tool: 'browser_click', arguments: { target: '#save-ticket' } },
        { tool: 'browser_open', arguments: { url: base + '/store', engine: 'chromium', snapshot: 'full' } },
        { tool: 'browser_click', arguments: { target: '#category-camping' } },
        { tool: 'browser_click', arguments: { target: '#add-lantern' } },
        { tool: 'browser_click', arguments: { target: '#open-cart' } },
        { tool: 'browser_fill', arguments: { target: '#customer', value: 'Ada Example' } },
        { tool: 'browser_fill', arguments: { target: '#email', value: 'ada@example.test' } },
        { tool: 'browser_fill', arguments: { target: '#address', value: '10 Pine Street' } },
        { tool: 'browser_click', arguments: { target: '#place-order' } },
        { tool: 'browser_open', arguments: { url: base + '/enterprise', engine: 'chromium' } },
        { tool: 'browser_fill', arguments: { target: '#ent-search', value: 'svc-0420' } },
        { tool: 'browser_click', arguments: { target: '#ent-edit-420' } },
        { tool: 'browser_fill', arguments: { target: '#ent-note', value: NOTE_60 } },
        { tool: 'browser_click', arguments: { target: '#ent-save' } },
        { tool: 'browser_text', arguments: { target: '#ent-result' } },
      ];
    }
    const raw = await mcp.call('browser_batch', { steps });
    const res = JSON.parse(raw);
    assert.equal(res.ok, true);
    if (task === 'dashboard') {
      assert.ok(res.results[0].result.snapshot.includes('Northstar'));
      assert.ok(res.results[4].result.snapshot.includes('Saved Northstar as Resolved'));
    } else if (task === 'store') {
      assert.ok(res.results[0].result.snapshot.includes('Lantern'));
      assert.ok(res.results[8].result.snapshot.includes('Order confirmed for Ada Example'));
    } else if (task === 'enterprise') {
      assert.ok(res.results[0].result.snapshot.includes('svc-0420'));
      assert.ok(res.results[5].result.text.includes(NOTE_60));
    } else {
      assert.ok(res.results[0].result.snapshot.includes('Northstar'));
      assert.ok(res.results[5].result.snapshot.includes('Lantern'));
      assert.ok(res.results[18].result.text.includes(NOTE_60));
    }
    const elapsed = performance.now() - t0;
    await mcp.call('browser_close', {}).catch(() => {});
    return elapsed;
  } finally {
    await mcp.stop();
  }
}

async function runThimorrowStepTask(base, task, extraEnv = {}) {
  const thBin = join(opts.thimorrow, 'node_modules', 'bloodwright', 'bin.mjs');
  const env = { ...process.env, CHROMIUM: CHROME, ...extraEnv };
  const mcp = new McpClient(process.execPath, [thBin, 'mcp', 'chromium'], env);
  try {
    await mcp.rpc('initialize', { protocolVersion: '2025-11-25', capabilities: {}, clientInfo: { name: 'bench', version: '1.0' } });
    mcp.notify('notifications/initialized');

    const t0 = performance.now();
    let actions;
    if (task === 'dashboard') {
      actions = [
        { op: 'goto', url: base + '/dashboard' },
        { op: 'fill', selector: '#search', value: 'Northstar' },
        { op: 'click', selector: '#edit-northstar' },
        { op: 'click', selector: '#resolve' },
        { op: 'click', selector: '#save-ticket' },
        { op: 'expectText', selector: '#status', value: 'Resolved' },
      ];
    } else if (task === 'store') {
      actions = [
        { op: 'goto', url: base + '/store' },
        { op: 'click', selector: '#category-camping' },
        { op: 'click', selector: '#add-lantern' },
        { op: 'click', selector: '#add-mug' },
        { op: 'click', selector: '#open-cart' },
        { op: 'fill', selector: '#customer', value: 'Ada Example' },
        { op: 'fill', selector: '#email', value: 'ada@example.test' },
        { op: 'fill', selector: '#address', value: '10 Pine Street' },
        { op: 'click', selector: '#place-order' },
        { op: 'expectText', selector: '#result', value: 'Order confirmed for Ada Example' },
      ];
    } else if (task === 'enterprise') {
      actions = [
        { op: 'goto', url: base + '/enterprise' },
        { op: 'fill', selector: '#ent-search', value: 'svc-0420' },
        { op: 'click', selector: '#ent-edit-420' },
        { op: 'fill', selector: '#ent-note', value: NOTE_60 },
        { op: 'click', selector: '#ent-save' },
        { op: 'expectText', selector: '#ent-result', value: 'Committed: ' + NOTE_60 },
      ];
    } else {
      actions = [
        { op: 'goto', url: base + '/dashboard' },
        { op: 'fill', selector: '#search', value: 'Northstar' },
        { op: 'click', selector: '#edit-northstar' },
        { op: 'click', selector: '#resolve' },
        { op: 'click', selector: '#save-ticket' },
        { op: 'goto', url: base + '/store' },
        { op: 'click', selector: '#category-camping' },
        { op: 'click', selector: '#add-lantern' },
        { op: 'click', selector: '#open-cart' },
        { op: 'fill', selector: '#customer', value: 'Ada Example' },
        { op: 'fill', selector: '#email', value: 'ada@example.test' },
        { op: 'fill', selector: '#address', value: '10 Pine Street' },
        { op: 'click', selector: '#place-order' },
        { op: 'goto', url: base + '/enterprise' },
        { op: 'fill', selector: '#ent-search', value: 'svc-0420' },
        { op: 'click', selector: '#ent-edit-420' },
        { op: 'fill', selector: '#ent-note', value: NOTE_60 },
        { op: 'click', selector: '#ent-save' },
        { op: 'expectText', selector: '#ent-result', value: 'Committed: ' + NOTE_60 },
      ];
    }
    const raw = await mcp.call('browser_step', { observe: 'full', actions });
    const res = JSON.parse(raw);
    assert.equal(res.ok, true, raw);
    return performance.now() - t0;
  } finally {
    await mcp.stop();
  }
}

async function runThimorrowNamedTask(base, task) {
  const thBin = join(opts.thimorrow, 'node_modules', 'bloodwright', 'bin.mjs');
  const env = { ...process.env, CHROMIUM: CHROME };
  const mcp = new McpClient(process.execPath, [thBin, 'mcp', 'chromium', '--origin', base], env);
  try {
    await mcp.rpc('initialize', { protocolVersion: '2025-11-25', capabilities: {}, clientInfo: { name: 'bench', version: '1.0' } });
    mcp.notify('notifications/initialized');

    const t0 = performance.now();
    if (task === 'dashboard') {
      await mcp.call('browser_navigate', { url: base + '/dashboard' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_type', { target: '#search', text: 'Northstar' });
      await mcp.call('browser_click', { target: '#edit-northstar' });
      await mcp.call('browser_click', { target: '#resolve' });
      await mcp.call('browser_click', { target: '#save-ticket' });
      await mcp.call('browser_snapshot', {});
    } else if (task === 'store') {
      await mcp.call('browser_navigate', { url: base + '/store' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_click', { target: '#category-camping' });
      await mcp.call('browser_click', { target: '#add-lantern' });
      await mcp.call('browser_click', { target: '#add-mug' });
      await mcp.call('browser_click', { target: '#open-cart' });
      await mcp.call('browser_type', { target: '#customer', text: 'Ada Example' });
      await mcp.call('browser_type', { target: '#email', text: 'ada@example.test' });
      await mcp.call('browser_type', { target: '#address', text: '10 Pine Street' });
      await mcp.call('browser_click', { target: '#place-order' });
      await mcp.call('browser_verify_text_visible', { text: 'Order confirmed for Ada Example' });
    } else if (task === 'enterprise') {
      await mcp.call('browser_navigate', { url: base + '/enterprise' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_type', { target: '#ent-search', text: 'svc-0420' });
      await mcp.call('browser_click', { target: '#ent-edit-420' });
      await mcp.call('browser_type', { target: '#ent-note', text: NOTE_60, slowly: true });
      await mcp.call('browser_click', { target: '#ent-save' });
      await mcp.call('browser_verify_text_visible', { text: NOTE_60 });
    } else {
      await mcp.call('browser_navigate', { url: base + '/dashboard' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_type', { target: '#search', text: 'Northstar' });
      await mcp.call('browser_click', { target: '#edit-northstar' });
      await mcp.call('browser_click', { target: '#resolve' });
      await mcp.call('browser_click', { target: '#save-ticket' });
      await mcp.call('browser_navigate', { url: base + '/store' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_click', { target: '#category-camping' });
      await mcp.call('browser_click', { target: '#add-lantern' });
      await mcp.call('browser_click', { target: '#open-cart' });
      await mcp.call('browser_type', { target: '#customer', text: 'Ada Example' });
      await mcp.call('browser_type', { target: '#email', text: 'ada@example.test' });
      await mcp.call('browser_type', { target: '#address', text: '10 Pine Street' });
      await mcp.call('browser_click', { target: '#place-order' });
      await mcp.call('browser_navigate', { url: base + '/enterprise' });
      await mcp.call('browser_type', { target: '#ent-search', text: 'svc-0420' });
      await mcp.call('browser_click', { target: '#ent-edit-420' });
      await mcp.call('browser_type', { target: '#ent-note', text: NOTE_60 });
      await mcp.call('browser_click', { target: '#ent-save' });
      await mcp.call('browser_verify_text_visible', { text: NOTE_60 });
    }
    return performance.now() - t0;
  } finally {
    await mcp.stop();
  }
}

async function runPlaywrightApiTask(base, task) {
  const { chromium } = await import(pathToFileURL(join(opts.deps, 'node_modules', 'playwright-core', 'index.mjs')).href);
  const t0 = performance.now();
  const browser = await chromium.launch({ executablePath: CHROME, headless: true });
  try {
    const page = await browser.newPage();
    if (task === 'dashboard') {
      await page.goto(base + '/dashboard');
      await page.locator('body').ariaSnapshot();
      await page.fill('#search', 'Northstar');
      await page.click('#edit-northstar');
      await page.click('#resolve');
      await page.click('#save-ticket');
      await page.locator('body').ariaSnapshot();
    } else if (task === 'store') {
      await page.goto(base + '/store');
      await page.locator('body').ariaSnapshot();
      await page.click('#category-camping');
      await page.click('#add-lantern');
      await page.click('#add-mug');
      await page.click('#open-cart');
      await page.fill('#customer', 'Ada Example');
      await page.fill('#email', 'ada@example.test');
      await page.fill('#address', '10 Pine Street');
      await page.click('#place-order');
      assert.ok((await page.locator('body').textContent()).includes('Order confirmed for Ada Example'));
    } else if (task === 'enterprise') {
      await page.goto(base + '/enterprise');
      await page.locator('body').ariaSnapshot();
      await page.fill('#ent-search', 'svc-0420');
      await page.click('#ent-edit-420');
      await page.locator('#ent-note').pressSequentially(NOTE_60);
      await page.click('#ent-save');
      assert.ok((await page.textContent('#ent-result')).includes(NOTE_60));
    } else {
      await page.goto(base + '/dashboard');
      await page.locator('body').ariaSnapshot();
      await page.fill('#search', 'Northstar');
      await page.click('#edit-northstar');
      await page.click('#resolve');
      await page.click('#save-ticket');
      await page.goto(base + '/store');
      await page.locator('body').ariaSnapshot();
      await page.click('#category-camping');
      await page.click('#add-lantern');
      await page.click('#open-cart');
      await page.fill('#customer', 'Ada Example');
      await page.fill('#email', 'ada@example.test');
      await page.fill('#address', '10 Pine Street');
      await page.click('#place-order');
      await page.goto(base + '/enterprise');
      await page.fill('#ent-search', 'svc-0420');
      await page.click('#ent-edit-420');
      await page.fill('#ent-note', NOTE_60);
      await page.click('#ent-save');
      assert.ok((await page.textContent('#ent-result')).includes(NOTE_60));
    }
    const elapsed = performance.now() - t0;
    await browser.close();
    return elapsed;
  } finally {
    await browser.close().catch(() => {});
  }
}

async function runPlaywrightMcpTask(base, task) {
  const pwMcpCli = join(opts.deps, 'node_modules', '@playwright', 'mcp', 'cli.js');
  const mcp = new McpClient(process.execPath, [pwMcpCli, '--headless', '--executable-path', CHROME, '--isolated'], process.env);
  try {
    await mcp.rpc('initialize', { protocolVersion: '2025-11-25', capabilities: {}, clientInfo: { name: 'bench', version: '1.0' } });
    mcp.notify('notifications/initialized');
    const t0 = performance.now();
    if (task === 'dashboard') {
      await mcp.call('browser_navigate', { url: base + '/dashboard' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_type', { target: '#search', text: 'Northstar' });
      await mcp.call('browser_click', { target: '#edit-northstar' });
      await mcp.call('browser_click', { target: '#resolve' });
      await mcp.call('browser_click', { target: '#save-ticket' });
      const s = await mcp.call('browser_snapshot', {});
      assert.ok(s.includes('Saved Northstar as Resolved'));
    } else if (task === 'store') {
      await mcp.call('browser_navigate', { url: base + '/store' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_click', { target: '#category-camping' });
      await mcp.call('browser_click', { target: '#add-lantern' });
      await mcp.call('browser_click', { target: '#add-mug' });
      await mcp.call('browser_click', { target: '#open-cart' });
      await mcp.call('browser_type', { target: '#customer', text: 'Ada Example' });
      await mcp.call('browser_type', { target: '#email', text: 'ada@example.test' });
      await mcp.call('browser_type', { target: '#address', text: '10 Pine Street' });
      await mcp.call('browser_click', { target: '#place-order' });
      const s = await mcp.call('browser_snapshot', {});
      assert.ok(s.includes('Order confirmed for Ada Example'));
    } else if (task === 'enterprise') {
      await mcp.call('browser_navigate', { url: base + '/enterprise' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_type', { target: '#ent-search', text: 'svc-0420' });
      await mcp.call('browser_click', { target: '#ent-edit-420' });
      await mcp.call('browser_type', { target: '#ent-note', text: NOTE_60, slowly: true });
      await mcp.call('browser_click', { target: '#ent-save' });
    } else {
      await mcp.call('browser_navigate', { url: base + '/dashboard' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_type', { target: '#search', text: 'Northstar' });
      await mcp.call('browser_click', { target: '#edit-northstar' });
      await mcp.call('browser_click', { target: '#resolve' });
      await mcp.call('browser_click', { target: '#save-ticket' });
      await mcp.call('browser_navigate', { url: base + '/store' });
      await mcp.call('browser_snapshot', {});
      await mcp.call('browser_click', { target: '#category-camping' });
      await mcp.call('browser_click', { target: '#add-lantern' });
      await mcp.call('browser_click', { target: '#open-cart' });
      await mcp.call('browser_type', { target: '#customer', text: 'Ada Example' });
      await mcp.call('browser_type', { target: '#email', text: 'ada@example.test' });
      await mcp.call('browser_type', { target: '#address', text: '10 Pine Street' });
      await mcp.call('browser_click', { target: '#place-order' });
      await mcp.call('browser_navigate', { url: base + '/enterprise' });
      await mcp.call('browser_type', { target: '#ent-search', text: 'svc-0420' });
      await mcp.call('browser_click', { target: '#ent-edit-420' });
      await mcp.call('browser_type', { target: '#ent-note', text: NOTE_60 });
      await mcp.call('browser_click', { target: '#ent-save' });
    }
    const elapsed = performance.now() - t0;
    await mcp.call('browser_close', {}).catch(() => {});
    return elapsed;
  } finally {
    await mcp.stop();
  }
}

// ============================================================================
// Suite 2: 40-Test Sharded Parallel Runner Benchmark (--workers 4)
// Exact same @playwright/test spec files + exact same Chromium binary!
// ============================================================================

async function generateE2ESpecs(dir, pwConfigPath, appUrl) {
  for (let f = 1; f <= 8; f++) {
    const tests = [];
    for (let t = 1; t <= 5; t++) {
      tests.push(`
  test('workflow ${f}-${t}: add, filter, complete, persist with clean context', async ({ page }) => {
    await page.goto(${JSON.stringify(appUrl)});
    await expect(page.locator('#saved-state')).toHaveText('unsaved');
    await page.locator('#task-input').fill('Task ${f}-${t} Alpha');
    await page.locator('#add-btn').click();
    await page.locator('#task-input').fill('Task ${f}-${t} Beta');
    await page.locator('#add-btn').click();
    await expect(page.locator('#summary')).toHaveText('2 tasks (0 done)');
    await page.locator('#filter').fill('Alpha');
    await expect(page.locator('#list li')).toHaveCount(1);
    await page.locator('#list input[type=checkbox]').first().check();
    await expect(page.locator('#summary')).toHaveText('2 tasks (1 done)');
    await page.locator('#save-local').click();
    await expect(page.locator('#saved-state')).toHaveText('saved:2');
  });`);
    }
    await writeFile(join(dir, `suite-${f}.spec.mjs`),
      `import { test, expect } from '@playwright/test';\ntest.describe('Suite ${f}', () => {${tests.join('\n')}\n});\n`);
  }
  await writeFile(pwConfigPath, `export default {
  testDir: ${JSON.stringify(dir)},
  testMatch: '*.spec.mjs',
  workers: 4,
  reporter: 'line',
  use: { headless: true, launchOptions: { executablePath: ${JSON.stringify(CHROME)} } },
};\n`);
}

async function sampleTreeMemWin(rootPid) {
  try {
    const ps = `$p = Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,Name,WorkingSetSize; $set = New-Object 'System.Collections.Generic.HashSet[int]'; [void]$set.Add(${rootPid}); $changed = $true; while ($changed) { $changed = $false; foreach ($x in $p) { if ($set.Contains([int]$x.ParentProcessId) -and -not $set.Contains([int]$x.ProcessId)) { [void]$set.Add([int]$x.ProcessId); $changed = $true } } }; $sum = 0L; $chr = 0; foreach ($x in $p) { if ($set.Contains([int]$x.ProcessId)) { $sum += [int64]$x.WorkingSetSize; if ($x.Name -like '*chrome*') { $chr++ } } }; Write-Output "$sum $chr"`;
    const { stdout } = await execFileAsync('powershell.exe', ['-NoProfile', '-Command', ps], { timeout: 3000 });
    const [bytes, chr] = stdout.trim().split(/\s+/).map(Number);
    return { mb: (bytes || 0) / (1024 * 1024), chromes: chr || 0 };
  } catch {
    return { mb: 0, chromes: 0 };
  }
}

async function sampleTreeMemLinux(rootPid) {
  try {
    const { stdout } = await execFileAsync('sh', ['-c', `
      ps -eo pid=,ppid=,rss=,comm= | awk -v root=${rootPid} '
      { ppid[$1]=$2; rss[$1]=$3; comm[$1]=$4 }
      END {
        in_tree[root]=1; changed=1;
        while (changed) {
          changed=0;
          for (p in ppid) if ((ppid[p] in in_tree) && !(p in in_tree)) { in_tree[p]=1; changed=1; }
        }
        sum=0; chr=0;
        for (p in in_tree) { sum += rss[p]; if (comm[p] ~ /chrom/) chr++; }
        printf "%.2f %d\\n", sum/1024.0, chr;
      }'`], { timeout: 2000 });
    const [mb, chr] = stdout.trim().split(/\s+/).map(Number);
    return { mb: mb || 0, chromes: chr || 0 };
  } catch {
    return { mb: 0, chromes: 0 };
  }
}

async function runTimedRunner(cmd, args, cwd, env, memPidOverride = 0) {
  const t0 = performance.now();
  const child = spawn(cmd, args, { cwd, env, stdio: ['ignore', 'pipe', 'pipe'] });
  let out = '', err = '';
  child.stdout.on('data', d => { out += d.toString(); });
  child.stderr.on('data', d => { err += d.toString(); });

  let peakMb = 0;
  let peakChromes = 0;
  let alive = true;
  const stopSample = new AbortController();
  const targetPid = memPidOverride || child.pid;
  const sampler = (async () => {
    while (alive) {
      const s = isWin ? await sampleTreeMemWin(targetPid) : await sampleTreeMemLinux(targetPid);
      if (s.mb > peakMb) peakMb = s.mb;
      if (s.chromes > peakChromes) peakChromes = s.chromes;
      await delay(isWin ? 250 : 100, undefined, { signal: stopSample.signal }).catch(() => {});
    }
  })();

  const code = await new Promise((res, rej) => {
    child.on('error', rej);
    child.on('exit', c => { alive = false; stopSample.abort(); res(c); });
  });
  const ms = performance.now() - t0;
  await sampler;
  return { code, ms, peakMb, peakChromes, out, err };
}

// ============================================================================
// Main Orchestrator
// ============================================================================

const srv = await startFixtureServer();
const results = { platform: process.platform, chrome: CHROME, runs: RUNS, mcp: {}, runner: {} };

try {
  if (opts.suite === 'all' || opts.suite === 'mcp') {
    const bwEnv = { ...process.env, BLOODWRIGHT_BROWSER_PATH: CHROME };
    const tasks = ['dashboard', 'store', 'enterprise', 'warm-loop'];
    const arms = [
      { name: 'playwright-mcp', fn: t => runPlaywrightMcpTask(srv.base, t) },
      { name: 'thimorrow-0.2.0-named', fn: t => runThimorrowNamedTask(srv.base, t) },
      { name: 'thimorrow-0.2.0-step', fn: t => runThimorrowStepTask(srv.base, t) },
      { name: 'thimorrow-0.2.0-step-fast', fn: t => runThimorrowStepTask(srv.base, t, { BLOOD_ADAPTIVE_CLICKS: '1', BLOOD_CLICK_ACK: '1' }) },
      { name: 'rk-0.6.1-cold', fn: t => runBwStyleMcpTask(process.execPath, [opts.upstream, 'mcp', '--engine', 'chromium'], bwEnv, srv.base, t) },
      { name: 'rk-0.6.1-warm', fn: t => runBwStyleMcpTask(process.execPath, [opts.upstream, 'mcp', '--engine', 'chromium', '--warm'], bwEnv, srv.base, t, 800) },
      { name: 'rk-0.6.1-batch', fn: t => runRaihankhanBatchTask(bwEnv, srv.base, t, true) },
      { name: 'playwright-api', fn: t => runPlaywrightApiTask(srv.base, t) },
      { name: 'v0.12.0-cold', fn: t => runBwStyleMcpTask(opts.native, ['mcp', '--engine', 'chromium'], bwEnv, srv.base, t) },
      { name: 'v0.12.0-warm', fn: t => runBwStyleMcpTask(opts.native, ['mcp', '--engine', 'chromium', '--warm'], bwEnv, srv.base, t, 800) },
      { name: 'v0.12.0-batch', fn: t => runOursBatchTask(bwEnv, srv.base, t) },
    ];

    for (const task of tasks) {
      results.mcp[task] = {};
      const samples = Object.fromEntries(arms.map(a => [a.name, []]));
      for (let r = 0; r < RUNS; r++) {
        const order = r % 2 === 0 ? arms : [...arms].reverse();
        for (const arm of order) {
          srv.clearPosts();
          try {
            const ms = await arm.fn(task);
            samples[arm.name].push(ms);
            console.error(`  [mcp/${task} run ${r + 1}/${RUNS}] ${arm.name}: ${ms.toFixed(1)} ms`);
          } catch (e) {
            console.error(`  [mcp/${task} run ${r + 1}/${RUNS}] ${arm.name}: FAILED (${e.message.split('\n')[0]})`);
            samples[arm.name].push(NaN);
          }
        }
      }
      for (const arm of arms) {
        const valid = samples[arm.name].filter(Number.isFinite);
        results.mcp[task][arm.name] = valid.length ? Number(median(valid).toFixed(1)) : null;
      }
    }

    console.log('\n=== SUITE 1: AI AGENT / MCP MEDIAN LATENCY (ms) ===');
    const hdr = ['Task', ...arms.map(a => a.name)];
    console.log('| ' + hdr.join(' | ') + ' |');
    console.log('| :--- | ' + arms.map(() => '---:').join(' | ') + ' |');
    for (const task of tasks) {
      console.log('| ' + task + ' | ' + arms.map(a => results.mcp[task][a.name] != null ? `${results.mcp[task][a.name]} ms` : 'ERR').join(' | ') + ' |');
    }
  }

  if (opts.suite === 'all' || opts.suite === 'runner') {
    const specDir = await mkdtemp(join(opts.thimorrow, 'bw-e2e-40-'));
    const pwConfigPath = join(opts.thimorrow, `pw-bench-${Date.now()}.config.mjs`);
    try {
      await generateE2ESpecs(specDir, pwConfigPath, srv.base + '/app');
      const pwBin = join(opts.thimorrow, 'node_modules', '@playwright', 'test', 'cli.js');
      const thBin = join(opts.thimorrow, 'node_modules', 'bloodwright', 'bin.mjs');
      const oursCli = join(root, 'packages', 'bloodwright', 'cli.js');

      const runnerArms = [
        {
          name: 'Playwright Test v1.66.1',
          cmd: process.execPath,
          args: [pwBin, 'test', '--workers=4', '--config', pwConfigPath],
          cwd: opts.thimorrow,
          env: { ...process.env },
        },
        {
          name: 'Thimorrow v0.2.0 (default)',
          cmd: existsSync(opts.node24) ? opts.node24 : process.execPath,
          args: [thBin, 'test', '--browser', 'chromium', '--workers', '4', specDir],
          cwd: opts.thimorrow,
          env: { ...process.env, CHROMIUM: CHROME },
        },
        {
          name: 'Thimorrow v0.2.0 (two-ctx reuse)',
          cmd: existsSync(opts.node24) ? opts.node24 : process.execPath,
          args: [thBin, 'test', '--browser', 'chromium', '--workers', '4', specDir],
          cwd: opts.thimorrow,
          env: { ...process.env, CHROMIUM: CHROME, PW_TEST_REUSE_CONTEXT: '1' },
        },
        {
          name: 'Thimorrow v0.2.0 (reuse+2ctx+adaptive+ack)',
          cmd: existsSync(opts.node24) ? opts.node24 : process.execPath,
          args: [thBin, 'test', '--browser', 'chromium', '--workers', '4', '--reuse-browser', specDir],
          cwd: opts.thimorrow,
          env: { ...process.env, CHROMIUM: CHROME, PW_TEST_REUSE_CONTEXT: '1', BLOOD_ADAPTIVE_CLICKS: '1', BLOOD_CLICK_ACK: '1' },
        },
        {
          name: 'raihankhan-rk v0.6.1 (default)',
          cmd: process.execPath,
          args: [opts.upstream, 'test', '--workers', '4', '--executable-path', CHROME, specDir],
          cwd: specDir,
          env: { ...process.env },
        },
        {
          name: 'raihankhan-rk v0.6.1 (--share-browser)',
          cmd: process.execPath,
          args: [opts.upstream, 'test', '--workers', '4', '--share-browser', '--executable-path', CHROME, specDir],
          cwd: specDir,
          env: { ...process.env },
        },
        {
          name: 'reyjakai v0.12.0 (isolated)',
          cmd: process.execPath,
          args: [oursCli, 'test', '--workers', '4', '--executable-path', CHROME, specDir],
          cwd: specDir,
          env: { ...process.env },
        },
        {
          name: 'reyjakai v0.12.0 (--share-browser)',
          cmd: process.execPath,
          args: [oursCli, 'test', '--workers', '4', '--share-browser', '--executable-path', CHROME, specDir],
          cwd: specDir,
          env: { ...process.env },
        },
        {
          name: 'reyjakai v0.12.0 (--in-process)',
          cmd: process.execPath,
          args: [oursCli, 'test', '--workers', '4', '--in-process', '--executable-path', CHROME, specDir],
          cwd: specDir,
          env: { ...process.env },
        },
        {
          name: 'reyjakai v0.12.0 (--daemon warm)',
          cmd: process.execPath,
          args: [oursCli, 'test', '--workers', '4', '--daemon', '--executable-path', CHROME, specDir],
          cwd: specDir,
          env: { ...process.env },
          isWarmDaemon: true,
        },
      ];

      const runnerRuns = Math.min(RUNS, 3);
      for (const arm of runnerArms) {
        const msList = [], mbList = [], chrList = [];
        let lastCode = -1, passed = 0;
        let daemonDir = null;
        let daemonPid = 0;
        try {
          let armArgs = arm.args;
          if (arm.isWarmDaemon) {
            daemonDir = await mkdtemp(join(tmpdir(), 'bw-bench-td-'));
            armArgs = [oursCli, '--daemon-dir', daemonDir, 'test', '--workers', '4', '--daemon', '--executable-path', CHROME, specDir];
            // Prime daemon + warm BrowserContext/Page standby pool before timed runs
            await runTimedRunner(arm.cmd, armArgs, arm.cwd, arm.env);
            await delay(300);
            try {
              const { stdout: stOut } = await execFileAsync(arm.cmd, [oursCli, '--daemon-dir', daemonDir, '--json', 'test', '--daemon-status'], { cwd: arm.cwd, env: arm.env });
              daemonPid = JSON.parse(stOut).pid || 0;
            } catch {}
          }
          for (let r = 0; r < runnerRuns; r++) {
            if (arm.isWarmDaemon && r > 0) await delay(250);
            const res = await runTimedRunner(arm.cmd, armArgs, arm.cwd, arm.env, daemonPid);
            lastCode = res.code;
            const m = /(\d+)\s+passed/.exec(res.out + '\n' + res.err);
            passed = m ? Number(m[1]) : 0;
            console.error(`  [runner 40-tests run ${r + 1}/${runnerRuns}] ${arm.name}: code=${res.code} passed=${passed} time=${(res.ms / 1000).toFixed(2)}s peakRAM=${res.peakMb.toFixed(0)}MiB peakChromes=${res.peakChromes}`);
            if (res.code !== 0) console.error('    STDERR:', (res.err || res.out).slice(0, 400));
            if (res.code === 0 && passed === 40) {
              msList.push(res.ms);
              mbList.push(res.peakMb);
              chrList.push(res.peakChromes);
            }
          }
        } finally {
          if (daemonDir) {
            await execFileAsync(arm.cmd, [oursCli, '--daemon-dir', daemonDir, 'test', '--daemon-stop'], { cwd: arm.cwd, env: arm.env }).catch(() => {});
            await rm(daemonDir, { recursive: true, force: true }).catch(() => {});
          }
        }
        results.runner[arm.name] = msList.length ? {
          passed: 40,
          failed: 0,
          medianMs: Number(median(msList).toFixed(1)),
          peakMemMiB: Number(median(mbList).toFixed(1)),
          peakChromeProcs: Math.round(median(chrList)),
        } : { passed, failed: 40 - passed, exitCode: lastCode };
      }

      console.log('\n=== SUITE 2: 40-TEST PARALLEL E2E SUITE (--workers 4, SAME CHROMIUM) ===');
      console.log('| Runner | Passed | Wall Time (median) | Peak Process-Tree RAM | Peak Chrome Processes |');
      console.log('| :--- | ---: | ---: | ---: | ---: |');
      for (const [name, r] of Object.entries(results.runner)) {
        if (r.medianMs != null) {
          console.log(`| ${name} | ${r.passed}/40 | ${(r.medianMs / 1000).toFixed(2)}s (${r.medianMs} ms) | ${r.peakMemMiB} MiB | ${r.peakChromeProcs} |`);
        } else {
          console.log(`| ${name} | ${r.passed}/40 (exit ${r.exitCode}) | FAIL | - | - |`);
        }
      }
    } finally {
      await rm(specDir, { recursive: true, force: true }).catch(() => {});
      await rm(pwConfigPath, { force: true }).catch(() => {});
    }
  }

  if (opts.output) {
    await writeFile(opts.output, JSON.stringify(results, null, 2));
  }
} finally {
  await srv.close();
}
