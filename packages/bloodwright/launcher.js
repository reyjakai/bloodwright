import { spawn } from 'node:child_process';
import { constants } from 'node:fs';
import { access, mkdtemp, readFile, rm, stat } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { basename, delimiter, isAbsolute, join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';

const windows = process.platform === 'win32';
const bloodNames = ['blood-browser'];
const chromiumNames = [
  'google-chrome', 'google-chrome-stable', 'chromium', 'chromium-browser',
  'chrome', 'microsoft-edge', 'microsoft-edge-stable', 'msedge', 'brave-browser', 'brave',
];
const chromiumLowMemoryFlags = [
  '--disable-background-networking', '--disable-component-update', '--disable-sync',
  '--disable-component-extensions-with-background-pages', '--disable-field-trial-config',
];
const managedFlags = new Set([
  '--remote-debugging-port', '--remote-debugging-address', '--remote-debugging-pipe',
  '--user-data-dir', '--headless', '--host', '--port', '--remote-allow-origins',
]);

async function isExecutable(path) {
  try {
    await access(path, constants.X_OK);
    return (await stat(path)).isFile();
  } catch {
    return false;
  }
}

async function findBinary(name, env) {
  if (name.includes('/') || (windows && name.includes('\\'))) {
    const path = resolve(name);
    return await isExecutable(path) ? path : undefined;
  }
  for (const directory of (env.PATH ?? env.Path ?? '').split(delimiter).filter(isAbsolute)) {
    const path = resolve(directory, windows && !name.endsWith('.exe') ? name + '.exe' : name);
    if (await isExecutable(path)) return path;
  }
}

export async function discoverBrowser({ engine = 'auto', executablePath, env = {} } = {}) {
  if (!['auto', 'blood', 'chromium'].includes(engine)) throw new Error('Unknown browser engine');
  const searchEnv = { ...process.env, ...env };
  const override = executablePath ?? searchEnv.BLOODWRIGHT_BROWSER_PATH;
  if (override !== undefined) {
    const path = await findBinary(override, searchEnv);
    if (!path) throw new Error('Configured browser executable is not executable or was not found');
    const kind = /^blood-browser(?:\.exe)?$/i.test(basename(path)) ? 'blood' : 'chromium';
    return { executablePath: path, engine: engine === 'auto' ? kind : engine };
  }
  for (const kind of engine === 'auto' ? ['blood', 'chromium'] : [engine]) {
    for (const name of kind === 'blood' ? bloodNames : chromiumNames) {
      const path = await findBinary(name, searchEnv);
      if (path) return { executablePath: path, engine: kind };
    }
  }
  throw new Error('No supported browser found; install one or set BLOODWRIGHT_BROWSER_PATH');
}

export function launchArgs(engine, profile, { headless = true, args = [], lowMemory = true } = {}) {
  if (engine === 'blood' && !headless) throw new Error('Blood Browser only supports headless launch');
  for (const arg of args) {
    const flag = arg.trim().split('=', 1)[0];
    const normalized = flag.replace(/^(?:--?|\/)/, '--').toLowerCase();
    if (managedFlags.has(normalized)) {
      throw new Error('Browser arguments must not override managed CDP, profile, or headless flags');
    }
  }
  const opensPage = args.some((arg) => {
    const value = arg.trim();
    return /^--?app=/.test(value) || (value !== '' && !value.startsWith('-') && !(windows && value.startsWith('/')));
  });
  return [
    '--remote-debugging-address=127.0.0.1', '--remote-debugging-port=0', '--user-data-dir=' + profile,
    ...(engine !== 'chromium' ? [] : [
      ...(headless ? ['--headless=new'] : []),
      '--no-first-run', '--no-default-browser-check',
      ...(opensPage ? [] : ['--no-startup-window']),
      '--disable-dev-shm-usage', '--enable-features=CDPScreenshotNewSurface',
      ...(lowMemory ? chromiumLowMemoryFlags : []),
    ]),
    ...args,
    ...(engine === 'chromium' ? [] : ['about:blank']),
  ];
}

export function operationTimeout(timeout = 30_000) {
  if (!Number.isInteger(timeout) || timeout < 0 || timeout > 2_147_483_647) {
    throw new Error('Timeout must be an integer from 0 to 2147483647 milliseconds');
  }
  return timeout;
}

function localEndpoint(port, path) {
  const number = Number(port);
  if (!Number.isInteger(number) || number < 1 || number > 65535 || !/^\/devtools\/browser\/[\w-]+$/.test(path)) return;
  return 'ws://127.0.0.1:' + number + path;
}

function signalProcess(child, signal, group = false) {
  if (!child.pid) return;
  try {
    if (group && !windows) process.kill(-child.pid, signal);
    else if (child.exitCode === null && child.signalCode === null) child.kill(signal);
  } catch (error) {
    if (error.code !== 'ESRCH') throw error;
  }
}

async function exitsWithin(exited, ms) {
  const controller = new AbortController();
  try {
    return await Promise.race([
      exited.then(() => true),
      delay(ms, false, { signal: controller.signal, ref: false }),
    ]);
  } finally {
    controller.abort();
  }
}

export async function launchBrowser(options = {}) {
  const timeout = operationTimeout(options.timeout);
  const browser = await discoverBrowser(options);
  const profile = await mkdtemp(join(tmpdir(), 'bloodwright-'));
  let child;
  try {
    // Chromium exits when this pipe closes, so it cannot outlive a killed or crashed parent.
    const pipe = browser.engine === 'chromium';
    const flags = launchArgs(browser.engine, profile, options);
    child = spawn(browser.executablePath, pipe ? ['--remote-debugging-pipe', ...flags] : flags, {
      env: { ...process.env, ...options.env },
      stdio: ['ignore', 'ignore', 'pipe', ...(pipe ? ['pipe', 'pipe'] : [])],
      detached: !windows,
      windowsHide: true,
    });
  } catch (error) {
    await rm(profile, { recursive: true, force: true });
    throw error;
  }
  let exited = false;
  const closed = new Promise((resolve) => child.once('close', () => {
    exited = true;
    resolve();
  }));
  let spawnError;
  child.on('error', (error) => { spawnError = error; });
  let stderr = '';
  let advertised;
  let announce;
  const announced = new Promise((resolve) => { announce = resolve; });
  for (const stream of child.stdio.slice(3)) stream.on('error', () => {}).resume();
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (chunk) => {
    if (advertised) return;
    stderr = (stderr + chunk).slice(-4096);
    const match = /DevTools listening on ws:\/\/(?:127\.0\.0\.1|localhost):(\d+)(\/devtools\/browser\/[\w-]+)\s/.exec(stderr);
    if (match) advertised = localEndpoint(match[1], match[2]);
    if (advertised) announce();
  });
  let cleanup;
  function close() {
    return cleanup ??= (async () => {
      try {
        signalProcess(child, 'SIGTERM');
        if (!await exitsWithin(closed, 4000)) {
          signalProcess(child, 'SIGKILL', true);
          if (!await exitsWithin(closed, 4000)) throw new Error('Browser did not exit');
        }
      } finally {
        await rm(profile, { recursive: true, force: true, maxRetries: 3 });
      }
    })();
  }
  const deadline = timeout ? performance.now() + timeout : Infinity;
  try {
    while (performance.now() < deadline) {
      if (spawnError) throw spawnError;
      if (exited || child.exitCode !== null || child.signalCode !== null) {
        throw new Error('Browser exited before its DevTools endpoint was ready');
      }
      const activePort = await readFile(join(profile, 'DevToolsActivePort'), 'utf8').catch(error => {
        if (error.code !== 'ENOENT') throw error;
        return '';
      });
      const [port, path = ''] = activePort.trim().split(/\r?\n/);
      const endpoint = localEndpoint(port, path) ?? advertised;
      if (endpoint) return { endpoint, pid: child.pid, close };
      const poll = new AbortController();
      await Promise.race([
        announced,
        delay(Math.max(0, Math.min(50, deadline - performance.now())), undefined, { signal: poll.signal }),
      ]);
      poll.abort();
    }
    throw new Error('Timed out waiting for the browser DevTools endpoint');
  } catch (error) {
    await close();
    throw error;
  }
}
