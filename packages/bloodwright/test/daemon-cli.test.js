import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { mkdtemp, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { getDaemonStatus, sendDaemonRequest, startDaemonServer, stopDaemon } from 'bloodwright-core/daemon';

const exec = promisify(execFile);
const cliPath = fileURLToPath(new URL('../cli.js', import.meta.url));
const executablePath = process.env.BLOODWRIGHT_TEST_CHROME;

test('serves local RPC errors and cleans up an idle daemon', async () => {
  const daemonDir = await mkdtemp(join(tmpdir(), 'bw-rpc-'));
  let server;
  try {
    assert.deepEqual(await getDaemonStatus({ daemonDir }), { running: false });
    assert.deepEqual(await stopDaemon({ daemonDir }), { stopped: false });
    server = await startDaemonServer({ daemonDir, idleTimeoutMs: 200 });
    if (process.platform !== 'win32') {
      assert.equal((await stat(join(daemonDir, 'daemon.sock'))).mode & 0o777, 0o600);
      assert.equal((await stat(join(daemonDir, 'daemon.pid'))).mode & 0o777, 0o600);
    }
    const options = { daemonDir, autoStart: false };
    assert.deepEqual(await sendDaemonRequest('listSessions', {}, options), []);
    await assert.rejects(sendDaemonRequest('constructor', {}, options), /Unknown daemon method/);
    const deadline = Date.now() + 2_000;
    while (Date.now() < deadline) {
      await delay(20);
      try {
        await stat(join(daemonDir, 'daemon.pid'));
      } catch (error) {
        if (error.code !== 'ENOENT') throw error;
        break;
      }
    }
    assert.deepEqual(await getDaemonStatus({ daemonDir }), { running: false });
  } finally {
    await server?.stop();
    await rm(daemonDir, { recursive: true, force: true });
  }
});

test('only one daemon can claim a directory with a stale PID file', async () => {
  const daemonDir = await mkdtemp(join(tmpdir(), 'bw-claim-'));
  const pidFile = join(daemonDir, 'daemon.pid');
  let servers = [];
  try {
    await writeFile(pidFile, '0', { mode: 0o600 });
    const results = await Promise.allSettled(Array.from({ length: 4 },
      () => startDaemonServer({ daemonDir, idleTimeoutMs: 0 })));
    servers = results.filter(result => result.status === 'fulfilled').map(result => result.value);
    assert.equal(servers.length, 1);
    for (const { reason } of results.filter(result => result.status === 'rejected')) {
      assert.match(reason.message, /Daemon already running/);
    }
    assert.equal(await readFile(pidFile, 'utf8'), String(process.pid));
    assert.deepEqual(await getDaemonStatus({ daemonDir }), { running: true, pid: process.pid });
  } finally {
    try {
      await Promise.all(servers.map(server => server.stop()));
    } finally {
      await rm(daemonDir, { recursive: true, force: true });
    }
  }
});

test('keeps CLI sessions alive across subprocesses and stops the daemon', {
  skip: !executablePath && 'Set BLOODWRIGHT_TEST_CHROME for live Chrome tests',
  timeout: 60_000,
}, async () => {
  const daemonDir = await mkdtemp(join(tmpdir(), 'bw-cli-'));
  const server = createServer((_, response) => response
    .writeHead(200, { 'Content-Type': 'text/html' })
    .end(`<!doctype html><title>Daemon fixture</title>
      <button onclick="document.querySelector('output').textContent = 'Updated'">Update</button>
      <output>Waiting</output>
      <label>Name <input></label>`));
  const cli = async (...args) => (await exec(process.execPath, [cliPath, ...args], {
    env: { ...process.env, BLOODWRIGHT_DAEMON_DIR: daemonDir, BLOODWRIGHT_BROWSER_PATH: executablePath },
    timeout: args[0] === 'open' ? 40_000 : 15_000,
  })).stdout.trim();
  try {
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    const url = 'http://127.0.0.1:' + server.address().port;
    assert.deepEqual(JSON.parse(await cli('daemon', 'status', '--json')), { running: false });
    const opened = JSON.parse(await cli('open', url, '--engine', 'chromium', '--session', 'fixture', '--json'));
    assert.equal(opened.title, 'Daemon fixture');
    assert.equal(opened.session, 'fixture');
    const evaluation = JSON.parse(await cli('eval',
      '(() => { const shared = { count: 12345678901234567890n }; const result = { a: shared, b: shared }; result.self = result; return result; })()',
      '-s', 'fixture', '--json'));
    assert.deepEqual(evaluation, {
      value: { a: { count: '12345678901234567890' }, b: { count: '12345678901234567890' }, self: '[Circular]' },
    });
    const first = await cli('snapshot', '-i', '-s', 'fixture');
    const button = first.match(/button "Update" \[ref=(e\d+)\]/)[1];
    const input = first.match(/textbox "Name" \[ref=(e\d+)\]/)[1];
    assert.equal(await cli('click', '@' + button, '-s', 'fixture'), 'ok');
    assert.equal(await cli('fill', input, 'Jo', '-s', 'fixture'), 'ok');
    const diff = JSON.parse(await cli('snapshot', '--interactive', '--diff', '--json', '-s', 'fixture'));
    assert.equal(diff.isDiff, true);
    assert.match(diff.text, /\+ .*value="Jo"/);
    assert.equal(await cli('text', 'output', '-s', 'fixture'), 'Updated');
    assert.equal(await cli('snapshot', '-i', '-d', '-s', 'fixture'), '(no changes)');
    assert.equal(await cli('sessions'), 'fixture');
    await assert.rejects(cli('click', '@e999', '-s', 'fixture'), { code: 1, stderr: /Unknown ref/ });
    assert.equal(JSON.parse(await cli('daemon', 'status', '--json')).running, true);
    assert.deepEqual(JSON.parse(await cli('daemon', 'stop', '--json')), { stopped: true });
    assert.deepEqual(JSON.parse(await cli('daemon', 'status', '--json')), { running: false });
  } finally {
    try {
      await stopDaemon({ daemonDir });
    } finally {
      server.close();
      await rm(daemonDir, { recursive: true, force: true });
    }
  }
});
