import { execFile, spawn } from 'node:child_process';
import { randomBytes, randomUUID, timingSafeEqual } from 'node:crypto';
import { once } from 'node:events';
import { chmod, lstat, mkdir, open, readdir, readFile, rename, rm, rmdir, writeFile } from 'node:fs/promises';
import { createConnection, createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { launchDirect } from './direct.js';
import { discoverBrowser, launchBrowser, operationTimeout } from './launcher.js';
import { createWarmSlot, disposeWarmSlot, runTestsInDaemon } from './runner.js';

const windows = process.platform === 'win32';
const exec = promisify(execFile);
const daemonFile = fileURLToPath(import.meta.url);
const MAX_LINE_BYTES = 16 * 1024 * 1024;
const MAX_RUNS_PER_DAEMON = 500;
const DEFAULT_IDLE_MS = 300_000;

export function resolveTestDaemonDir(daemonDir) {
  if (daemonDir) return join(resolve(daemonDir), 'test-daemon');
  if (process.env.BLOODWRIGHT_TEST_DAEMON_DIR) return resolve(process.env.BLOODWRIGHT_TEST_DAEMON_DIR);
  return join(process.env.XDG_RUNTIME_DIR || tmpdir(), 'bloodwright-test-' + (process.getuid?.() ?? 'user'));
}

function unavailable(error) {
  return error.code === 'ENOENT' || error.code === 'ECONNREFUSED';
}

function processAlive(pid) {
  if (!Number.isInteger(pid) || pid <= 0) return false;
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    if (error.code === 'EPERM') return true;
    if (error.code !== 'ESRCH') throw error;
    return false;
  }
}

async function checkDirectory(path) {
  const info = await lstat(path);
  if (!info.isDirectory() || (!windows && (info.uid !== process.getuid() || (info.mode & 0o077)))) {
    throw new Error('Test daemon directory must be a private directory owned by the current user: ' + path);
  }
}

let cachedWindowsSid;
async function currentWindowsSid() {
  if (cachedWindowsSid) return cachedWindowsSid;
  const system = join(process.env.SystemRoot || 'C:\\Windows', 'System32');
  const { stdout } = await exec(join(system, 'whoami.exe'), ['/user', '/fo', 'csv', '/nh'], { windowsHide: true });
  const match = /"([^"]+)"\s*,\s*"(S-1-[^"]+)"/.exec(stdout.trim());
  if (!match) throw new Error('Could not resolve current Windows user SID');
  cachedWindowsSid = match[2];
  return cachedWindowsSid;
}

async function restrictWindowsAccess(path, isDir) {
  const system = join(process.env.SystemRoot || 'C:\\Windows', 'System32');
  const icacls = join(system, 'icacls.exe');
  const sid = await currentWindowsSid();
  const perm = isDir ? `*${sid}:(OI)(CI)F` : `*${sid}:F`;
  await exec(icacls, [path, '/reset'], { windowsHide: true });
  await exec(icacls, [path, '/inheritance:r', '/grant:r', perm], { windowsHide: true });
}

async function removeEmptyClaim(lock) {
  for (let attempt = 0; ; attempt++) {
    try {
      await rmdir(lock);
      return;
    } catch (error) {
      if (['ENOENT', 'ENOTEMPTY', 'EEXIST'].includes(error.code)) return;
      if (!['EBUSY', 'EPERM'].includes(error.code) || attempt >= 50) throw error;
      await delay(20);
    }
  }
}

async function recoverClaim(lock) {
  const owners = await readdir(lock).catch(error => {
    if (error.code !== 'ENOENT') throw error;
  });
  if (!owners) return true;
  if (!owners.length) {
    const info = await lstat(lock).catch(error => {
      if (error.code !== 'ENOENT') throw error;
    });
    if (!info || Date.now() - info.mtimeMs < 1_000) return !info;
  } else {
    const owner = owners.length === 1 && owners[0];
    const pid = owner && /^(\d+)-[\da-f-]{36}$/.exec(owner)?.[1];
    if (!pid || processAlive(Number(pid))) return false;
    await removeEmptyClaim(join(lock, owner));
  }
  await removeEmptyClaim(lock);
  return true;
}

async function claim(dir, pidFile) {
  const lock = join(dir, 'daemon.claim');
  const owner = process.pid + '-' + randomUUID();
  const candidate = join(dir, 'daemon.claim-' + owner);
  const deadline = Date.now() + 3_000;
  await mkdir(candidate, { mode: 0o700 });
  try {
    await mkdir(join(candidate, owner), { mode: 0o700 });
    for (;;) {
      if (await recoverClaim(lock)) {
        try {
          await rename(candidate, lock);
          break;
        } catch (error) {
          if (!['EBUSY', 'EEXIST', 'ENOTEMPTY', 'EPERM'].includes(error.code)) throw error;
        }
      }
      if (Date.now() >= deadline) throw new Error('Timed out claiming test daemon directory: ' + dir);
      await delay(20);
    }
    try {
      if (processAlive(Number(await readFile(pidFile, 'utf8')))) {
        throw new Error('Test daemon already running in ' + dir);
      }
      await rm(pidFile, { force: true });
    } catch (error) {
      if (error.code !== 'ENOENT') throw error;
    }
    await writeFile(pidFile, String(process.pid), { mode: 0o600, flag: 'wx' });
    if (windows) await restrictWindowsAccess(pidFile, false);
  } finally {
    await rm(candidate, { force: true, recursive: true });
    await removeEmptyClaim(join(lock, owner));
    await removeEmptyClaim(lock);
  }
}

async function prepareDir(dir) {
  // Check lstat BEFORE mkdir/chmod/icacls so symlinks/junctions or insecure existing dirs are rejected cleanly!
  let existed = false;
  try {
    await checkDirectory(dir);
    existed = true;
  } catch (error) {
    if (error.code !== 'ENOENT') throw error;
  }
  if (!existed) {
    await mkdir(dir, { recursive: true, mode: 0o700 });
    await checkDirectory(dir);
    if (windows) await restrictWindowsAccess(dir, true);
    else await chmod(dir, 0o700);
    await checkDirectory(dir);
  }
}

function tokensMatch(expected, actual) {
  if (typeof expected !== 'string' || typeof actual !== 'string') return false;
  const a = Buffer.from(expected, 'utf8');
  const b = Buffer.from(actual, 'utf8');
  return a.length === b.length && timingSafeEqual(a, b);
}

function parseIdleMs() {
  const raw = process.env.BLOODWRIGHT_TEST_DAEMON_IDLE_MS;
  if (raw === undefined || raw === '') return DEFAULT_IDLE_MS;
  const n = Number(raw);
  if (!Number.isFinite(n) || n < 0) return DEFAULT_IDLE_MS;
  return n === 0 ? 0 : Math.max(1_000, Math.floor(n));
}

export async function testDaemonRequest(dir, method, params, timeout = 300_000) {
  await checkDirectory(dir);
  let options = { path: join(dir, 'test-daemon.sock') };
  let token;
  if (windows) {
    const metadata = JSON.parse(await readFile(join(dir, 'test-daemon.json'), 'utf8'));
    options = { host: '127.0.0.1', port: metadata.port };
    token = metadata.token;
  }
  const id = randomUUID();
  const payload = JSON.stringify({ id, method, params, token }) + '\n';
  return new Promise((done, reject) => {
    const socket = createConnection(options);
    socket.setNoDelay(true);
    const timer = timeout ? setTimeout(() => finish(new Error('Test daemon request timed out: ' + method)), timeout) : undefined;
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
    socket.on('close', () => finish(new Error('Test daemon disconnected before responding')));
    socket.on('data', chunk => {
      buffer += chunk;
      if (Buffer.byteLength(buffer, 'utf8') > MAX_LINE_BYTES) {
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
}

export async function ensureTestDaemon({ daemonDir, timeout = 15_000 } = {}) {
  const dir = resolveTestDaemonDir(daemonDir);
  try {
    return await testDaemonRequest(dir, 'status', {}, 1_500);
  } catch (error) {
    if (!unavailable(error)) throw error;
  }
  await prepareDir(dir);
  let spawnError;
  const child = spawn(process.execPath, [daemonFile, '--serve', dir], {
    detached: true,
    stdio: 'ignore',
    windowsHide: true,
  });
  child.on('error', error => { spawnError = error; });
  child.unref();
  const deadline = performance.now() + operationTimeout(timeout);
  for (;;) {
    if (spawnError) throw spawnError;
    try {
      return await testDaemonRequest(dir, 'status', {}, 1_500);
    } catch (error) {
      if (!unavailable(error)) throw error;
    }
    if (performance.now() >= deadline) throw new Error('Timed out starting Bloodwright test daemon');
    await delay(25);
  }
}

async function captureOutput(fn) {
  const out = [];
  const err = [];
  const origOut = process.stdout.write;
  const origErr = process.stderr.write;
  const formatChunk = (chunk, encoding) => {
    const enc = (typeof encoding === 'string' && encoding && encoding !== 'buffer') ? encoding : 'utf8';
    if (Buffer.isBuffer(chunk)) return chunk.toString('utf8');
    if (ArrayBuffer.isView(chunk)) {
      return Buffer.from(chunk.buffer, chunk.byteOffset, chunk.byteLength).toString('utf8');
    }
    if (typeof chunk === 'string') {
      return enc === 'utf8' || enc === 'utf-8' ? chunk : Buffer.from(chunk, enc).toString('utf8');
    }
    return String(chunk);
  };
  const makeWriter = list => function write(chunk, encoding, cb) {
    if (typeof encoding === 'function') { cb = encoding; encoding = undefined; }
    list.push(formatChunk(chunk, encoding));
    if (cb) cb();
    return true;
  };
  process.stdout.write = makeWriter(out);
  process.stderr.write = makeWriter(err);
  try {
    const value = await fn();
    return { value, stdout: out.join(''), stderr: err.join('') };
  } catch (error) {
    const wrapped = (error && typeof error === 'object') ? error : new Error(String(error));
    wrapped.stdout = out.join('');
    wrapped.stderr = err.join('');
    throw wrapped;
  } finally {
    process.stdout.write = origOut;
    process.stderr.write = origErr;
  }
}

async function serveTestDaemon(dir) {
  await prepareDir(dir);
  // Move out of caller's working directory so daemon never locks a temp specDir on Windows or breaks on deleted cwd
  try { process.chdir(dir); } catch {}
  const pidFile = join(dir, 'test-daemon.pid');
  const sockFile = join(dir, 'test-daemon.sock');
  const metaFile = join(dir, 'test-daemon.json');
  await claim(dir, pidFile);
  if (!windows) await rm(sockFile, { force: true });

  const token = windows ? randomBytes(32).toString('hex') : null;
  const idleMs = parseIdleMs();
  let runsServed = 0;
  let activeRuns = 0;
  let stopping = false;
  let idleTimer;
  let runChain = Promise.resolve();
  const activeAbortControllers = new Set();
  const sockets = new Set();

  // Warm browser + standby BrowserContext/Page pool
  let warmHost = null; // { key, launched, client, slots: [], pendingRefills: Set<Promise>, targetSlots, closing }

  async function closeWarmHost(host = warmHost) {
    if (!host) return;
    if (warmHost === host) warmHost = null;
    if (host.closing) return host.closing;
    host.closing = (async () => {
      if (host.pendingRefills.size) {
        await Promise.allSettled([...host.pendingRefills]);
      }
      const slots = host.slots.splice(0);
      await Promise.allSettled(slots.map(s => disposeWarmSlot(s)));
      await host.client?.close().catch(() => {});
      await host.launched?.close().catch(() => {});
    })();
    return host.closing;
  }

  async function ensureWarmHost(options, workers, cdpTimeout) {
    const key = JSON.stringify({
      executablePath: options.executablePath ?? '',
      engine: options.engine ?? 'auto',
      headless: options.headless !== false,
      chromiumSandbox: options.chromiumSandbox !== false,
    });
    if (warmHost && !warmHost.closing && warmHost.key === key) {
      warmHost.targetSlots = Math.min(8, Math.max(warmHost.targetSlots, workers));
      warmHost.client.setTimeout(cdpTimeout);
      return warmHost;
    }
    if (warmHost) await closeWarmHost(warmHost);
    const discovered = await discoverBrowser(options);
    const isBlood = discovered.engine === 'blood';
    const launchTimeout = cdpTimeout === 0 ? 0 : Math.max(cdpTimeout, 30_000);
    const launched = await launchBrowser({
      ...options,
      executablePath: discovered.executablePath,
      engine: discovered.engine,
      args: isBlood ? [...(options.args ?? []), '--no-startup-window'] : options.args,
      env: isBlood && process.platform === 'linux'
        ? { BLOOD_BROWSER_PAGE_FORK: '1', ...(options.env ?? {}) }
        : options.env,
      timeout: launchTimeout,
    });
    let client;
    try {
      client = await launchDirect({ cdpUrl: launched.endpoint, sharedPid: launched.pid, timeout: cdpTimeout });
    } catch (error) {
      await launched.close().catch(() => {});
      throw error;
    }
    const host = {
      key,
      launched,
      client,
      slots: [],
      pendingRefills: new Set(),
      targetSlots: Math.min(8, Math.max(1, workers)),
      launchOptions: {
        executablePath: discovered.executablePath,
        engine: discovered.engine,
        headless: options.headless !== false,
      },
      closing: null,
    };
    client.once('disconnect', () => {
      void closeWarmHost(host);
    });
    warmHost = host;
    return host;
  }

  function scheduleRefill(host, targetCount) {
    if (!host || host.closing || stopping || warmHost !== host) return;
    if (!host.launchOptions.headless) return;
    const cap = Math.min(8, Math.max(1, targetCount));
    const deficit = cap - (host.slots.length + host.pendingRefills.size);
    for (let i = 0; i < deficit; i++) {
      let p;
      p = (async () => {
        try {
          const slot = await createWarmSlot(host.client, {
            engine: host.launchOptions.engine,
            executablePath: host.launchOptions.executablePath,
            timeout: 30_000,
          });
          if (host.closing || stopping || warmHost !== host || host.slots.length >= cap) {
            await disposeWarmSlot(slot);
            return null;
          }
          host.slots.push(slot);
          return slot;
        } catch {
          return null;
        } finally {
          host.pendingRefills.delete(p);
        }
      })();
      host.pendingRefills.add(p);
    }
  }

  function makeSharedRuntime(host) {
    return {
      sharedBrowser: true,
      getClient: async () => host.client,
      hasWarmSlot: () => host.slots.length > 0 || host.pendingRefills.size > 0,
      wantsWarmSlot: () => !stopping && !host.closing && warmHost === host && host.slots.length < host.targetSlots,
      async takeWarmSlot() {
        if (host.slots.length > 0) return host.slots.shift();
        if (host.pendingRefills.size > 0) {
          const first = host.pendingRefills.values().next().value;
          if (first) {
            await first.catch(() => {});
            if (host.slots.length > 0) return host.slots.shift();
          }
        }
        return null;
      },
      returnWarmSlot(entry) {
        if (stopping || host.closing || warmHost !== host || entry.client !== host.client) return false;
        if (host.slots.length >= host.targetSlots) return false;
        host.slots.push(entry);
        return true;
      },
    };
  }

  function resetIdleTimer() {
    clearTimeout(idleTimer);
    if (!idleMs || stopping || activeRuns > 0) return;
    idleTimer = setTimeout(() => { void shutdownDaemon(); }, idleMs);
    idleTimer.unref();
  }

  const server = createServer(socket => {
    if (stopping) {
      socket.destroy();
      return;
    }
    sockets.add(socket);
    socket.setNoDelay(true);
    socket.setEncoding('utf8');
    let buf = '';
    let handled = false;
    const clientAbort = new AbortController();
    socket.on('close', () => {
      sockets.delete(socket);
      clientAbort.abort(new Error('Test daemon client disconnected'));
    });
    socket.on('error', () => {});
    socket.on('data', chunk => {
      if (handled) return;
      buf += chunk;
      if (Buffer.byteLength(buf, 'utf8') > MAX_LINE_BYTES) {
        socket.destroy();
        return;
      }
      const nl = buf.indexOf('\n');
      if (nl === -1) return;
      handled = true;
      const line = buf.slice(0, nl);
      handleRequest(line, socket, clientAbort.signal).catch(() => {
        if (!socket.destroyed) socket.destroy();
      });
    });
  });

  async function shutdownDaemon(graceSocket = null) {
    if (stopping) return;
    stopping = true;
    clearTimeout(idleTimer);
    const serverClosed = new Promise(done => server.close(() => done()));
    for (const ac of activeAbortControllers) ac.abort(new Error('Test daemon shutting down'));
    for (const sock of [...sockets]) {
      if (sock !== graceSocket) sock.destroy();
    }
    if (graceSocket && !graceSocket.destroyed) {
      await Promise.race([once(graceSocket, 'close').catch(() => {}), delay(500)]);
      if (!graceSocket.destroyed) graceSocket.destroy();
    }
    await serverClosed;
    await Promise.race([runChain.catch(() => {}), delay(3_000)]);
    await closeWarmHost(warmHost);
    await rm(sockFile, { force: true }).catch(() => {});
    await rm(metaFile, { force: true }).catch(() => {});
    await rm(pidFile, { force: true }).catch(() => {});
    process.exit(0);
  }

  process.on('SIGINT', () => { void shutdownDaemon(); });
  process.on('SIGTERM', () => { void shutdownDaemon(); });

  async function handleRequest(line, socket, clientSignal) {
    let req;
    try {
      req = JSON.parse(line);
    } catch {
      socket.end(JSON.stringify({ id: null, error: { message: 'Invalid JSON request' } }) + '\n');
      return;
    }
    const reply = (payload, afterWrite) => {
      if (!socket.destroyed && socket.writable) {
        socket.end(JSON.stringify(payload) + '\n', afterWrite);
      } else if (afterWrite) {
        afterWrite();
      }
    };
    if (!req || typeof req !== 'object' || Array.isArray(req)) {
      reply({ id: null, error: { message: 'Invalid test daemon request' } });
      return;
    }
    if (windows && !tokensMatch(token, req.token)) {
      reply({ id: req.id ?? null, error: { message: 'Unauthorized test daemon request' } });
      return;
    }
    if (req.method === 'status') {
      resetIdleTimer();
      reply({
        id: req.id,
        result: {
          running: true,
          pid: process.pid,
          runsServed,
          warmBrowser: Boolean(warmHost && !warmHost.closing),
          warmSlots: warmHost?.slots.length ?? 0,
        },
      });
      return;
    }
    if (req.method === 'stop') {
      reply({ id: req.id, result: { stopped: true, pid: process.pid } }, () => {
        void shutdownDaemon(socket);
      });
      return;
    }
    if (req.method !== 'run') {
      reply({ id: req.id, error: { message: 'Unknown test daemon method: ' + String(req.method) } });
      return;
    }
    const executeQueued = async () => {
      if (stopping) throw new Error('Test daemon is shutting down');
      activeRuns++;
      clearTimeout(idleTimer);
      const runAbort = new AbortController();
      activeAbortControllers.add(runAbort);
      const onClientAbort = () => runAbort.abort(clientSignal.reason);
      if (clientSignal.aborted) runAbort.abort(clientSignal.reason);
      else clientSignal.addEventListener('abort', onClientAbort, { once: true });

      let prevCwd = dir;
      try {
        try { prevCwd = process.cwd(); } catch { prevCwd = dir; }
        const params = (req.params && typeof req.params === 'object') ? req.params : {};
        const workers = params.workers === undefined ? 1 : params.workers;
        if (!Number.isSafeInteger(workers) || workers < 1) {
          throw new Error('Workers must be a positive integer');
        }
        const effectiveTimeout = operationTimeout(params.timeout);
        const cdpTimeout = effectiveTimeout === 0 ? 0 : Math.max(effectiveTimeout, 30_000);
        const inProcess = params.inProcess !== undefined
          ? Boolean(params.inProcess)
          : (!params.threads && !params.isolateBrowsers);
        const canUseWarmHost = !params.isolateBrowsers && !params.cdpUrl && params.transport !== 'pipe';
        let host = null;
        if (canUseWarmHost && inProcess) {
          host = await ensureWarmHost({
            executablePath: params.executablePath,
            engine: params.engine,
            headless: params.headless,
            chromiumSandbox: params.chromiumSandbox,
          }, workers, cdpTimeout);
        }
        const sharedRuntime = host ? makeSharedRuntime(host) : null;
        const reqCwd = params.cwd ? resolve(params.cwd) : prevCwd;
        process.chdir(reqCwd);
        const { value, stdout, stderr } = await captureOutput(() => runTestsInDaemon(
          params.paths ?? [],
          {
            workers,
            timeout: effectiveTimeout,
            grep: params.grep,
            durations: Boolean(params.durations),
            executablePath: params.executablePath,
            engine: params.engine,
            headless: params.headless,
            chromiumSandbox: params.chromiumSandbox,
            cdpUrl: params.cdpUrl,
            transport: params.transport,
            shareBrowser: Boolean(params.shareBrowser),
            isolateBrowsers: Boolean(params.isolateBrowsers),
            threads: Boolean(params.threads),
            inProcess,
          },
          { sharedRuntime, cwd: reqCwd, signal: runAbort.signal },
        ));
        runsServed++;
        return { result: { ...value, stdout, stderr, runsServed }, host, workers };
      } finally {
        try { process.chdir(prevCwd); } catch { try { process.chdir(dir); } catch {} }
        clientSignal.removeEventListener('abort', onClientAbort);
        activeAbortControllers.delete(runAbort);
        activeRuns--;
      }
    };

    const job = runChain.then(executeQueued, executeQueued);
    runChain = job.then(() => {}, () => {});
    try {
      const { result, host, workers } = await job;
      const hitCap = runsServed >= MAX_RUNS_PER_DAEMON;
      reply({ id: req.id, result }, () => {
        if (hitCap) {
          void shutdownDaemon(socket);
        } else {
          if (host) scheduleRefill(host, Math.min(8, Math.max(1, workers)));
          resetIdleTimer();
        }
      });
    } catch (error) {
      reply({
        id: req.id,
        error: {
          message: String(error?.message ?? error),
          stdout: error?.stdout || '',
          stderr: error?.stderr || '',
        },
      }, () => {
        resetIdleTimer();
      });
    }
  }

  await new Promise((resolveListen, rejectListen) => {
    server.once('error', rejectListen);
    if (windows) server.listen(0, '127.0.0.1', resolveListen);
    else server.listen(sockFile, resolveListen);
  });
  if (windows) {
    const { port } = server.address();
    const tmpMeta = join(dir, 'test-daemon-' + randomUUID() + '.json');
    let handle;
    try {
      // Create empty file with wx, lock NTFS ACL to current user FIRST, then write plaintext token, then atomic rename!
      handle = await open(tmpMeta, 'wx', 0o600);
      await restrictWindowsAccess(tmpMeta, false);
      await handle.writeFile(JSON.stringify({ pid: process.pid, port, token }), 'utf8');
      await handle.close();
      handle = undefined;
      await rename(tmpMeta, metaFile);
    } finally {
      if (handle) await handle.close().catch(() => {});
      await rm(tmpMeta, { force: true }).catch(() => {});
    }
  } else {
    await chmod(sockFile, 0o600);
  }
  resetIdleTimer();
}

if (process.argv[1] && resolve(process.argv[1]) === daemonFile && process.argv[2] === '--serve' && process.argv[3]) {
  serveTestDaemon(resolve(process.argv[3])).catch(error => {
    process.stderr.write('bloodwright test-daemon: ' + String(error?.message ?? error) + '\n');
    process.exit(1);
  });
}
