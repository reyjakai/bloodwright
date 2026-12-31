import { EventEmitter } from 'node:events';
import { openRawWebSocketTransport, pipeTransport, webSocketTransport } from './cdp-transport.js';
import { launchBrowser, launchBrowserPipe, operationTimeout, resolveAutoCdpUrl } from './launcher.js';

const maxDiscoveryBytes = 65_536;

function endpointUrl(input) {
  let url;
  try {
    url = new URL(input);
  } catch {
    throw new Error('Expected a valid CDP URL');
  }
  if (!['http:', 'https:', 'ws:', 'wss:'].includes(url.protocol) || url.username || url.password || url.hash) {
    throw new Error('CDP URL must use HTTP(S) or WS(S) without user information or a fragment');
  }
  return url;
}

async function discoveryPayload(body) {
  if (!body) throw new Error('CDP discovery returned invalid JSON');
  const reader = body.getReader();
  const decoder = new TextDecoder('utf-8', { fatal: true });
  let size = 0;
  let json = '';
  let complete = false;
  try {
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      size += value.byteLength;
      if (size > maxDiscoveryBytes) throw new Error('CDP discovery response was too large');
      json += decoder.decode(value, { stream: true });
    }
    complete = true;
    return JSON.parse(json + decoder.decode());
  } finally {
    if (!complete) void reader.cancel().catch(() => {});
    reader.releaseLock();
  }
}

async function discoverWebSocket(input, timeout, signal) {
  const resolved = input === 'auto' ? await resolveAutoCdpUrl() : input;
  const url = endpointUrl(resolved);
  if (url.protocol === 'ws:' || url.protocol === 'wss:') return url;
  url.pathname = url.pathname.replace(/\/$/, '') + '/json/version';
  const response = await fetch(url, {
    redirect: 'error',
    signal: timeout ? AbortSignal.any([AbortSignal.timeout(timeout), ...(signal ? [signal] : [])]) : signal,
  }).catch(() => {
    signal?.throwIfAborted();
    throw new Error('CDP HTTP discovery failed');
  });
  if (!response.ok) {
    await response.body?.cancel();
    throw new Error('CDP discovery returned HTTP ' + response.status);
  }
  const payload = await discoveryPayload(response.body).catch(() => {
    signal?.throwIfAborted();
    throw new Error('CDP discovery returned invalid or oversized JSON');
  });
  const ws = endpointUrl(payload?.webSocketDebuggerUrl);
  if (ws.protocol !== 'ws:' && ws.protocol !== 'wss:') throw new Error('CDP discovery did not return a WebSocket URL');
  if (url.protocol === 'https:' && ws.protocol !== 'wss:') throw new Error('HTTPS discovery returned an insecure WebSocket URL');
  if (ws.hostname !== url.hostname || (ws.port || (ws.protocol === 'wss:' ? '443' : '80'))
      !== (url.port || (url.protocol === 'https:' ? '443' : '80'))) {
    throw new Error('CDP discovery returned a different WebSocket host or port');
  }
  return ws;
}

async function openWebSocket(url, timeout, signal) {
  signal?.throwIfAborted();
  return new Promise((resolve, reject) => {
    const socket = new WebSocket(url);
    const timer = timeout ? setTimeout(() => fail('CDP WebSocket connection timed out'), timeout) : undefined;
    function cleanup() {
      clearTimeout(timer);
      socket.removeEventListener('open', open);
      socket.removeEventListener('error', error);
      socket.removeEventListener('close', error);
      signal?.removeEventListener('abort', abort);
    }
    function fail(message) {
      cleanup();
      socket.close();
      reject(new Error(message));
    }
    function error() {
      fail('CDP WebSocket connection failed');
    }
    function abort() {
      cleanup();
      socket.close();
      reject(signal.reason);
    }
    function open() {
      cleanup();
      resolve(socket);
    }
    socket.addEventListener('open', open);
    socket.addEventListener('error', error);
    socket.addEventListener('close', error);
    signal?.addEventListener('abort', abort, { once: true });
  });
}

export class CDPClient extends EventEmitter {
  #transport;
  #timeout;
  #pending = new Map();
  #id = 0;
  #finished = false;
  #local;
  #pid;

  constructor(transport, timeout, local, pid) {
    super();
    this.setMaxListeners(0);
    this.#transport = typeof transport.addEventListener === 'function' ? webSocketTransport(transport) : transport;
    this.#timeout = timeout;
    this.#local = local;
    this.#pid = pid;
    const finish = reason => this.#finish(reason);
    this.#transport.listen({ message: data => this.#handle(data), error: finish, close: finish });
  }

  get pid() {
    return this.#local?.pid ?? this.#pid;
  }

  setTimeout(timeout) {
    this.#timeout = timeout;
  }

  #finish(reason) {
    if (this.#finished) return;
    this.#finished = true;
    for (const { timer, reject } of this.#pending.values()) {
      clearTimeout(timer);
      reject(new Error(reason));
    }
    this.#pending.clear();
    this.#transport.close();
    if (this.#local) void this.#local.close().catch(() => {});
    this.emit('disconnect');
  }

  #handle(data) {
    let message;
    try {
      if (typeof data !== 'string') throw new Error();
      message = JSON.parse(data);
      if (!message || typeof message !== 'object' || Array.isArray(message)) throw new Error();
    } catch {
      this.#finish('Invalid CDP message');
      return;
    }
    if (typeof message.id === 'number') {
      const pending = this.#pending.get(message.id);
      if (!pending) return;
      this.#pending.delete(message.id);
      clearTimeout(pending.timer);
      if (message.error) {
        const error = new Error(typeof message.error.message === 'string' ? message.error.message : 'CDP command failed');
        if (typeof message.error.code === 'number') error.code = message.error.code;
        pending.reject(error);
      } else {
        pending.resolve(message.result ?? {});
      }
    } else if (typeof message.method === 'string') {
      this.emit('event', message);
    }
  }

  async send(method, params = {}, sessionId) {
    if (this.#finished || !this.#transport.isOpen()) throw new Error('CDP client is closed');
    const id = ++this.#id;
    const payload = JSON.stringify({ id, method, params, sessionId });
    return new Promise((resolve, reject) => {
      const timer = this.#timeout ? setTimeout(() => {
        this.#pending.delete(id);
        reject(new Error('CDP command timed out: ' + method));
      }, this.#timeout) : undefined;
      this.#pending.set(id, { resolve, reject, timer });
      try {
        this.#transport.send(payload);
      } catch (error) {
        this.#pending.delete(id);
        clearTimeout(timer);
        reject(error);
      }
    });
  }

  sendBatch(commands, { settled = false } = {}) {
    const combine = list => (settled ? Promise.allSettled(list) : Promise.all(list));
    if (!commands.length) return Promise.resolve([]);
    if (commands.length === 1 || Object.hasOwn(this, 'send') || typeof this.#transport.sendBatch !== 'function') {
      return combine(commands.map(([method, params = {}, sessionId]) => this.send(method, params, sessionId)));
    }
    if (this.#finished || !this.#transport.isOpen()) {
      const err = new Error('CDP client is closed');
      return settled ? Promise.resolve(commands.map(() => ({ status: 'rejected', reason: err }))) : Promise.reject(err);
    }
    const count = commands.length;
    const payloads = new Array(count);
    const ids = new Array(count);
    const baseId = this.#id;
    // Serialize ALL payloads BEFORE mutating #id, #pending, or creating timers so a JSON.stringify
    // failure (e.g. BigInt / circular ref) never leaks pending entries/timers or causes unhandled rejections.
    try {
      for (let i = 0; i < count; i++) {
        const [method, params = {}, sessionId] = commands[i];
        const id = baseId + i + 1;
        ids[i] = id;
        payloads[i] = JSON.stringify({ id, method, params, sessionId });
      }
    } catch (error) {
      return settled ? Promise.resolve(commands.map(() => ({ status: 'rejected', reason: error }))) : Promise.reject(error);
    }
    this.#id = baseId + count;
    const promises = new Array(count);
    const entries = new Array(count);
    for (let i = 0; i < count; i++) {
      const [method] = commands[i];
      const id = ids[i];
      promises[i] = new Promise((resolve, reject) => {
        const timer = this.#timeout ? setTimeout(() => {
          this.#pending.delete(id);
          reject(new Error('CDP command timed out: ' + method));
        }, this.#timeout) : undefined;
        const entry = { resolve, reject, timer };
        entries[i] = entry;
        this.#pending.set(id, entry);
      });
    }
    try {
      this.#transport.sendBatch(payloads);
    } catch (error) {
      for (let i = 0; i < count; i++) {
        this.#pending.delete(ids[i]);
        clearTimeout(entries[i].timer);
        entries[i].reject(error);
      }
      return combine(promises);
    }
    return combine(promises);
  }

  async close() {
    if (this.#local?.gracefulClose && !this.#finished && this.#transport.isOpen()) {
      try {
        this.#transport.send(JSON.stringify({ id: ++this.#id, method: 'Browser.close', params: {} }));
      } catch {}
      try {
        await this.#local.close(true);
      } finally {
        this.#finish('CDP client is closed');
      }
      return;
    }
    this.#finish('CDP client is closed');
    await this.#local?.close();
  }
}

async function connect(endpoint, timeout, local, signal, pid) {
  const url = await discoverWebSocket(endpoint, timeout, signal);
  const transport = url.protocol === 'ws:'
    ? await openRawWebSocketTransport(url, timeout, signal)
    : await openWebSocket(url, timeout, signal);
  return new CDPClient(transport, timeout, local, pid);
}

async function launchPipe(options, timeout, signal) {
  const local = await launchBrowserPipe(options, signal);
  const client = new CDPClient(pipeTransport(local.pipeIn, local.pipeOut), timeout, local);
  const abort = () => { void client.close().catch(() => {}); };
  signal?.addEventListener('abort', abort, { once: true });
  try {
    signal?.throwIfAborted();
    await client.send('Browser.getVersion');
    return client;
  } catch (error) {
    await client.close();
    signal?.throwIfAborted();
    throw new Error('Browser exited before its DevTools pipe was ready or did not respond: ' + error.message, { cause: error });
  } finally {
    signal?.removeEventListener('abort', abort);
  }
}

export async function connectDirect(endpoint, { timeout } = {}) {
  return connect(endpoint, operationTimeout(timeout));
}

export async function launchDirect(options = {}, signal) {
  const timeout = operationTimeout(options.timeout);
  if (options.cdpUrl !== undefined) return connect(options.cdpUrl, timeout, undefined, signal, options.sharedPid);
  if (options.transport === 'pipe' || (options.transport !== 'websocket' && process.platform !== 'win32')) {
    return launchPipe(options, timeout, signal);
  }
  const local = await launchBrowser(options, signal);
  try {
    return await connect(local.endpoint, timeout, local, signal);
  } catch (error) {
    await local.close();
    throw error;
  }
}
