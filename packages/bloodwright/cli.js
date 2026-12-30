#!/usr/bin/env node
// Ultra-thin CLI entrypoint: avoids importing mcp/session/playwright/direct-session
// on normal daemon client commands so CLI cold startup stays minimal.
import { randomUUID } from 'node:crypto';
import { lstat, readFile } from 'node:fs/promises';
import { createConnection } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

const windows = process.platform === 'win32';
let cachedVersion;
async function getVersion() {
  if (!cachedVersion) {
    const manifest = JSON.parse(await readFile(new URL('./package.json', import.meta.url), 'utf8'));
    cachedVersion = manifest.version;
  }
  return cachedVersion;
}

function operationTimeout(timeout = 30_000) {
  if (!Number.isInteger(timeout) || timeout < 0 || timeout > 2_147_483_647) {
    throw new Error('Timeout must be an integer from 0 to 2147483647 milliseconds');
  }
  return timeout;
}

function resolveDaemonDir(daemonDir) {
  return resolve(daemonDir ?? process.env.BLOODWRIGHT_DAEMON_DIR
    ?? join(process.env.XDG_RUNTIME_DIR || tmpdir(), 'bloodwright-' + (process.getuid?.() ?? 'user')));
}

function unavailable(error) {
  return error.code === 'ENOENT' || error.code === 'ECONNREFUSED';
}

async function fastDaemonRequest(dir, method, params, timeout) {
  const info = await lstat(dir);
  if (!info.isDirectory() || (!windows && (info.uid !== process.getuid() || (info.mode & 0o077)))) {
    throw new Error('Daemon directory must be a private directory owned by the current user: ' + dir);
  }
  let options = { path: join(dir, 'daemon.sock') };
  let token;
  if (windows) {
    const metadata = JSON.parse(await readFile(join(dir, 'daemon.json'), 'utf8'));
    options = { host: '127.0.0.1', port: metadata.port };
    token = metadata.token;
  }
  const id = randomUUID();
  const payload = JSON.stringify({ id, method, params, token, timeout }) + '\n';
  return new Promise((done, reject) => {
    const socket = createConnection(options);
    socket.setNoDelay(true);
    const timer = timeout && setTimeout(() => finish(new Error('Daemon request timed out: ' + method)), timeout);
    function finish(error, result) {
      clearTimeout(timer);
      socket.destroy();
      if (error) reject(error);
      else done(result);
    }
    let buffer = '';
    socket.setEncoding('utf8');
    socket.once('connect', () => socket.write(payload));
    socket.on('error', finish);
    socket.on('close', () => finish(new Error('Daemon disconnected before responding')));
    socket.on('data', (chunk) => {
      buffer += chunk;
      const newline = buffer.indexOf('\n');
      if (newline === -1) return;
      try {
        const response = JSON.parse(buffer.slice(0, newline));
        if (response.id !== id) throw new Error('Mismatched daemon response');
        if (response.error) throw new Error(response.error.message);
        finish(null, response.result);
      } catch (error) {
        finish(error);
      }
    });
  });
}

async function sendFastOrStart(method, params, { daemonDir, timeout }) {
  const dir = resolveDaemonDir(daemonDir);
  const t = operationTimeout(timeout);
  try {
    return await fastDaemonRequest(dir, method, params, t);
  } catch (error) {
    if (!unavailable(error)) throw error;
  }
  const { ensureDaemon } = await import('./daemon.js');
  await ensureDaemon({ daemonDir: dir });
  return fastDaemonRequest(dir, method, params, t);
}

const help = `Usage: bloodwright [global options] <command>

  open <url> [--engine auto|blood|chromium] [--headed] [--cdp-url <url>]
  snapshot [--diff|-d] [--interactive|-i]
  click <target>           fill <target> <value>   type <target> <text>
  press [target] <key>     hover <target>          select <target> <value>
  text [target]            eval <expression>       screenshot [path] [--full-page]
  back | forward | reload
  tabs | tab new [url] | tab switch <index> | tab close [index]
  wait <ms-or-selector>
  status | sessions | close
  daemon start | stop | status
  mcp [--engine auto|blood|chromium] [--headed] [--cdp-url <url>]
  test [paths...] [--workers N] [--executable-path PATH] [--headless] [--no-sandbox] [--share-browser] [--threads] [--in-process] [--daemon] [--daemon-stop] [--daemon-status] [--timeout MS]

Targets can be snapshot refs (@e1 or e1) or CSS selectors.
Playwright-specific selectors require the optional playwright package. Tab indexes are zero-based.
Global options: --session, -s <name>  --json  --timeout <ms>  --daemon-dir <dir>
                --help, -h            --version, -v`;

const commands = {
  open: [1, 1],
  snapshot: [0, 0],
  click: [1, 1],
  fill: [2, 2],
  type: [2, 2],
  press: [1, 2],
  hover: [1, 1],
  select: [2, 2],
  text: [0, 1],
  eval: [1, 1],
  screenshot: [0, 1],
  back: [0, 0],
  forward: [0, 0],
  reload: [0, 0],
  tabs: [0, 0],
  wait: [1, 1],
  status: [0, 0],
  sessions: [0, 0, 'listSessions'],
  close: [0, 0],
  mcp: [0, 0],
  test: [0, Infinity],
  'tab new': [0, 1, 'newTab'],
  'tab switch': [1, 1, 'switchTab'],
  'tab close': [0, 1, 'closeTab'],
  'daemon start': [0, 0],
  'daemon stop': [0, 0],
  'daemon status': [0, 0],
};

const browserOptions = ['engine', 'headed', 'cdp-url'];
const commandOptions = {
  open: browserOptions,
  mcp: browserOptions,
  snapshot: ['diff', 'interactive'],
  screenshot: ['full-page'],
  test: ['workers', 'executable-path', 'headless', 'no-sandbox', 'share-browser', 'isolate-browsers', 'threads', 'in-process', 'daemon', 'daemon-stop', 'daemon-status'],
};

const timedCommands = new Set([
  'open', 'click', 'fill', 'type', 'hover', 'select', 'text', 'screenshot', 'back', 'forward', 'reload',
]);

function hasCommandTimeout(method, params) {
  return timedCommands.has(method)
    || (method === 'press' && params.target !== undefined)
    || (method === 'wait' && !/^\d+$/.test(params.target))
    || (method === 'newTab' && params.url !== undefined);
}

function tabIndex(value) {
  if (value === undefined) return;
  const index = Number(value);
  if (!/^\d+$/.test(value) || !Number.isSafeInteger(index)) throw new Error('Tab index must be a non-negative integer');
  return index;
}

function parameters(method, [first, second], options) {
  switch (method) {
    case 'open':
      return { url: first, engine: options.engine, headless: options.headed ? false : undefined, cdpUrl: options['cdp-url'] };
    case 'snapshot': return { diff: options.diff, interactive: options.interactive };
    case 'fill':
    case 'select': return { target: first, value: second };
    case 'type': return { target: first, text: second };
    case 'press': return second === undefined ? { key: first } : { target: first, key: second };
    case 'click':
    case 'hover':
    case 'text':
    case 'wait': return { target: first };
    case 'eval': return { expression: first };
    case 'screenshot': return { path: first === undefined ? undefined : resolve(first), fullPage: options['full-page'] };
    case 'newTab': return { url: first };
    case 'switchTab':
    case 'closeTab': return { index: tabIndex(first) };
    default: return {};
  }
}

function humanOutput(method, result) {
  switch (method) {
    case 'snapshot':
    case 'text': return result.text;
    case 'eval': return typeof result.value === 'string' ? result.value : JSON.stringify(result.value ?? null);
    case 'screenshot': return result.path ?? result.base64;
    case 'tabs': return result.tabs.map(tab => `${tab.active ? '*' : ' '} ${tab.tabIndex} ${tab.url}`).join('\n');
    case 'listSessions': return result.length ? result.join('\n') : '(no sessions)';
    case 'status': return result.open ? `${result.session}: ${result.url ?? '(no tabs)'}` : `${result.session}: closed`;
    case 'close': return result.closed ? `Closed ${result.session}` : `${result.session}: closed`;
    case 'daemon start':
    case 'daemon status': return result.running ? `Daemon running (PID ${result.pid})` : 'Daemon not running';
    case 'daemon stop': return result.stopped ? 'Daemon stopped' : 'Daemon not running';
    default: return result?.url ?? 'ok';
  }
}

async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      session: { type: 'string', short: 's' },
      json: { type: 'boolean' },
      timeout: { type: 'string' },
      'daemon-dir': { type: 'string' },
      help: { type: 'boolean', short: 'h' },
      version: { type: 'boolean', short: 'v' },
      engine: { type: 'string' },
      headed: { type: 'boolean' },
      'cdp-url': { type: 'string' },
      diff: { type: 'boolean', short: 'd' },
      interactive: { type: 'boolean', short: 'i' },
      'full-page': { type: 'boolean' },
      workers: { type: 'string' },
      'executable-path': { type: 'string' },
      headless: { type: 'boolean' },
      'no-sandbox': { type: 'boolean' },
      'share-browser': { type: 'boolean' },
      'isolate-browsers': { type: 'boolean' },
      threads: { type: 'boolean' },
      'in-process': { type: 'boolean' },
      daemon: { type: 'boolean' },
      'daemon-stop': { type: 'boolean' },
      'daemon-status': { type: 'boolean' },
    },
  });
  if (values.help || (!positionals.length && !values.version)) {
    process.stdout.write(help + '\n');
    return;
  }
  if (values.version) {
    const version = await getVersion();
    process.stdout.write((values.json ? JSON.stringify({ version }) : version) + '\n');
    return;
  }

  const [verb, ...args] = positionals;
  const command = verb === 'tab' || verb === 'daemon' ? verb + ' ' + (args.shift() ?? '') : verb;
  if (!Object.hasOwn(commands, command)) throw new Error('Unknown command: ' + command.trim());
  const [min, max, method = command] = commands[command];
  if (args.length < min || args.length > max) throw new Error('Incorrect number of arguments for ' + command);
  for (const flags of Object.values(commandOptions)) {
    for (const flag of flags) {
      if (values[flag] !== undefined && !commandOptions[command]?.includes(flag)) {
        throw new Error('--' + flag + ' is not valid for ' + command);
      }
    }
  }
  if (values.engine !== undefined && !['auto', 'blood', 'chromium'].includes(values.engine)) {
    throw new Error('Engine must be auto, blood, or chromium');
  }
  let timeout;
  if (values.timeout !== undefined) {
    if (!/^\d+$/.test(values.timeout)) throw new Error('Timeout must be a non-negative integer in milliseconds');
    timeout = operationTimeout(Number(values.timeout));
  }
  const daemonDir = values['daemon-dir'];
  let result;
  switch (command) {
    case 'test': {
      const workers = values.workers;
      if (workers !== undefined && !/^\d+$/.test(workers)) throw new Error('Workers must be a positive integer');
      if (values['daemon-stop'] || values['daemon-status'] || values.daemon) {
        const MAX_DAEMON_LINE_BYTES = 16 * 1024 * 1024;
        const testDir = daemonDir
          ? join(resolve(daemonDir), 'test-daemon')
          : resolve(process.env.BLOODWRIGHT_TEST_DAEMON_DIR
            || join(process.env.XDG_RUNTIME_DIR || tmpdir(), 'bloodwright-test-' + (process.getuid?.() ?? 'user')));
        const sendTestDaemon = async (method, params, reqTimeout) => {
          const info = await lstat(testDir);
          if (!info.isDirectory() || (!windows && (info.uid !== process.getuid() || (info.mode & 0o077)))) {
            throw new Error('Test daemon directory must be a private directory owned by the current user: ' + testDir);
          }
          let options = { path: join(testDir, 'test-daemon.sock') };
          let token;
          if (windows) {
            const metadata = JSON.parse(await readFile(join(testDir, 'test-daemon.json'), 'utf8'));
            options = { host: '127.0.0.1', port: metadata.port };
            token = metadata.token;
          }
          const id = randomUUID();
          const payload = JSON.stringify({ id, method, params, token }) + '\n';
          return new Promise((done, reject) => {
            const socket = createConnection(options);
            socket.setNoDelay(true);
            const timer = reqTimeout ? setTimeout(() => finish(new Error('Test daemon request timed out: ' + method)), reqTimeout) : undefined;
            function finish(error, res) {
              clearTimeout(timer);
              socket.destroy();
              if (error) reject(error);
              else done(res);
            }
            let buffer = '';
            socket.setEncoding('utf8');
            socket.once('connect', () => socket.write(payload));
            socket.on('error', finish);
            socket.on('close', () => finish(new Error('Test daemon disconnected before responding')));
            socket.on('data', chunk => {
              buffer += chunk;
              if (Buffer.byteLength(buffer, 'utf8') > MAX_DAEMON_LINE_BYTES) {
                finish(new Error('Test daemon response exceeded maximum size'));
                return;
              }
              const newline = buffer.indexOf('\n');
              if (newline === -1) return;
              try {
                const response = JSON.parse(buffer.slice(0, newline));
                if (!response || typeof response !== 'object' || response.id !== id) {
                  throw new Error('Mismatched test daemon response');
                }
                if (response.error) {
                  const err = new Error(response.error.message || 'Test daemon error');
                  err.stdout = response.error.stdout || '';
                  err.stderr = response.error.stderr || '';
                  throw err;
                }
                finish(null, response.result);
              } catch (error) {
                finish(error);
              }
            });
          });
        };
        if (values['daemon-stop']) {
          try {
            await sendTestDaemon('stop', {}, 30_000);
            result = { stopped: true };
          } catch (error) {
            if (unavailable(error)) result = { stopped: false };
            else throw error;
          }
          process.stdout.write((values.json ? JSON.stringify(result) : (result.stopped ? 'Test daemon stopped' : 'Test daemon not running')) + '\n');
          return;
        }
        if (values['daemon-status']) {
          try {
            result = await sendTestDaemon('status', {}, 1_500);
          } catch (error) {
            if (unavailable(error)) result = { running: false };
            else throw error;
          }
          process.stdout.write((values.json ? JSON.stringify(result)
            : (result.running ? `Test daemon running (PID ${result.pid}, runs ${result.runsServed}, warmSlots ${result.warmSlots})` : 'Test daemon not running')) + '\n');
          return;
        }
        const runParams = {
          cwd: process.cwd(),
          paths: args,
          workers: workers === undefined ? 1 : Number(workers),
          executablePath: values['executable-path'],
          headless: values.headless,
          chromiumSandbox: !values['no-sandbox'],
          shareBrowser: values['share-browser'],
          isolateBrowsers: values['isolate-browsers'],
          threads: values.threads,
          inProcess: values['in-process'] ?? (!values.threads && !values['isolate-browsers']),
          timeout,
        };
        const reqTimeout = timeout === 0 ? 0 : Math.min(2_147_483_647, Math.max(300_000, (timeout ?? 30_000) * 4));
        const runWithFlush = async () => {
          try {
            return await sendTestDaemon('run', runParams, reqTimeout);
          } catch (error) {
            if (error?.stdout) process.stdout.write(error.stdout);
            if (error?.stderr) process.stderr.write(error.stderr);
            throw error;
          }
        };
        let daemonResult;
        try {
          daemonResult = await runWithFlush();
        } catch (error) {
          if (unavailable(error)) {
            const { ensureTestDaemon } = await import('./test-daemon.js');
            await ensureTestDaemon({ daemonDir });
            daemonResult = await runWithFlush();
          } else {
            throw error;
          }
        }
        if (daemonResult.stdout) process.stdout.write(daemonResult.stdout);
        if (daemonResult.stderr) process.stderr.write(daemonResult.stderr);
        process.exitCode = daemonResult.failed ? 1 : 0;
        return;
      }
      const { runTests } = await import('./runner.js');
      const { failed } = await runTests(args, {
        workers: workers === undefined ? undefined : Number(workers),
        executablePath: values['executable-path'], headless: values.headless,
        chromiumSandbox: !values['no-sandbox'], shareBrowser: values['share-browser'],
        isolateBrowsers: values['isolate-browsers'], threads: values.threads,
        inProcess: values['in-process'], timeout,
      });
      process.exitCode = failed ? 1 : 0;
      return;
    }
    case 'mcp': {
      const { startMcpServer } = await import('./mcp.js');
      await startMcpServer({
        defaults: {
          defaultEngine: values.engine, defaultHeadless: values.headed ? false : undefined,
          defaultCdpUrl: values['cdp-url'], defaultSession: values.session, defaultTimeout: timeout,
        },
      }).closed;
      return;
    }
    case 'daemon start': {
      const { ensureDaemon } = await import('./daemon.js');
      result = await ensureDaemon({ daemonDir });
      break;
    }
    case 'daemon stop': {
      try {
        await fastDaemonRequest(resolveDaemonDir(daemonDir), 'daemonStop', {}, 30_000);
        result = { stopped: true };
      } catch (error) {
        if (unavailable(error)) result = { stopped: false };
        else throw error;
      }
      break;
    }
    case 'daemon status': {
      try {
        result = await fastDaemonRequest(resolveDaemonDir(daemonDir), 'daemonStatus', {}, 1_000);
      } catch (error) {
        if (unavailable(error)) result = { running: false };
        else throw error;
      }
      break;
    }
    default: {
      const params = parameters(method, args, values);
      const timed = hasCommandTimeout(method, params);
      const commandTimeout = timed ? operationTimeout(timeout) : timeout;
      const requestTimeout = timed && commandTimeout
        ? Math.min(2_147_483_647, commandTimeout + 1_000) : timeout;
      result = await sendFastOrStart(method, {
        ...params, session: values.session, timeout: commandTimeout,
      }, { daemonDir, timeout: requestTimeout });
    }
  }
  process.stdout.write((values.json ? JSON.stringify(result) : humanOutput(method, result)) + '\n');
}

try {
  await main();
} catch (error) {
  process.stderr.write('bloodwright: ' + String(error?.message ?? error).split('\n')[0] + '\n');
  process.exitCode = 1;
}
