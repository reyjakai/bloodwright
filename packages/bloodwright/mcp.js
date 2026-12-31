import { lstatSync, realpathSync } from 'node:fs';
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';
import manifest from './package.json' with { type: 'json' };
import { SessionManager } from './session.js';

const protocolVersions = ['2024-11-05', '2025-03-26', '2025-06-18', '2025-11-25'];
const maxLineBytes = 1_048_576;
const maxBatchSize = 32;
const maxInFlight = 16;
const string = { type: 'string', maxLength: 65_536 };
const url = { ...string, maxLength: 8_192, description: 'URL to open (http:, https:, about:blank, or file: inside BLOODWRIGHT_MCP_OUTPUT_DIR / working directory).' };
const path = { ...string, maxLength: 4_096, description: 'Output file path inside BLOODWRIGHT_MCP_OUTPUT_DIR (or current working directory). Omit to return an inline PNG image.' };
const boolean = { type: 'boolean' };
const index = { type: 'integer', minimum: 0, description: 'Zero-based tab index.' };
const timeout = { type: 'integer', minimum: 0, maximum: 2_147_483_647, description: 'Milliseconds; 0 disables the timeout.' };
const selector = { ...string, maxLength: 8_192, description: 'A snapshot ref such as @e1, or a Playwright selector.' };

function tool(name, method, description, properties = {}, required = []) {
  return {
    method,
    definition: {
      name: 'browser_' + name,
      description,
      inputSchema: {
        type: 'object',
        properties: { ...properties, session: { ...string, maxLength: 256, description: 'Named browser session.' } },
        ...(required.length ? { required } : {}),
        additionalProperties: false,
      },
    },
  };
}

const tools = [
  tool('open', 'open', 'Open a URL in a new or existing browser session.', {
    url,
    engine: { ...string, enum: ['auto', 'blood', 'chromium'], description: 'Browser engine to launch (auto, blood, or chromium).' },
    waitUntil: { ...string, enum: ['load', 'domcontentloaded', 'commit'], description: 'Navigation lifecycle event to wait for before returning.' },
    executablePath: { ...string, maxLength: 4_096, description: 'Explicit path to a browser executable.' },
    cdpUrl: { ...string, maxLength: 8_192, description: 'Existing Chrome DevTools Protocol HTTP or WebSocket endpoint URL to attach to, or "auto" to attach to a running local Chrome/Edge/Brave with remote debugging enabled.' },
    headless: { ...boolean, description: 'Run the browser without a visible window (default true).' },
    lowMemory: { ...boolean, description: 'Enable low-memory browser flags (default true).' },
    timeout,
  }, ['url']),
  tool('snapshot', 'snapshot', 'Read an ARIA snapshot as structured JSON ({session, url, title, snapshot, snapshotIsDiff, snapshotChanged, interactive, refsCount}). Use refs such as @e1 in later actions.', {
    diff: { ...boolean, description: 'Return only changes since the last snapshot of this tab (inherits previous interactive mode if interactive is omitted).' },
    interactive: { ...boolean, description: 'Show only interactive elements (for diff: true, inherits the previous snapshot\'s interactive mode if omitted).' },
  }),
  tool('click', 'click', 'Click an element.', { target: selector }, ['target']),
  tool('fill', 'fill', 'Replace the value of an input.', { target: selector, value: { ...string, description: 'Value to set on the input, textarea, or editable element.' } }, ['target', 'value']),
  tool('type', 'type', 'Type text into an element one key at a time.', { target: selector, text: { ...string, description: 'Text to type sequentially into the target element.' } }, ['target', 'text']),
  tool('press', 'press', 'Press a key in a target or in the active page.', { key: { ...string, description: 'Key name or chord (e.g. Enter, Tab, ArrowDown, Control+a).' }, target: selector }, ['key']),
  tool('hover', 'hover', 'Hover over an element.', { target: selector }, ['target']),
  tool('select', 'select', 'Select an option by value or label.', { target: selector, value: { ...string, description: 'Option value attribute or visible label to select.' } }, ['target', 'value']),
  tool('text', 'text', 'Read visible text from an element or the page.', { target: selector }),
  tool('eval', 'eval', 'Evaluate a JavaScript expression in the active page.', { expression: { ...string, description: 'JavaScript expression to evaluate in the active page context.' } }, ['expression']),
  tool('screenshot', 'screenshot', 'Capture the active page as a PNG or save it to a path.', { path, fullPage: { ...boolean, description: 'Capture the full scrollable page instead of only the viewport.' } }),
  tool('tabs', 'tabs', 'List tabs in a browser session.'),
  tool('new_tab', 'newTab', 'Open and activate a new tab.', { url: { ...string, maxLength: 8_192, description: 'Optional URL to open in the new tab.' } }),
  tool('switch_tab', 'switchTab', 'Activate a tab by its zero-based index.', { index }, ['index']),
  tool('close_tab', 'closeTab', 'Close a tab by index, or close the active tab.', { index }),
  tool('back', 'back', 'Navigate back in the active tab.'),
  tool('forward', 'forward', 'Navigate forward in the active tab.'),
  tool('reload', 'reload', 'Reload the active tab.'),
  tool('wait', 'wait', 'Wait for a duration in milliseconds or until an element is visible.', {
    target: {
      description: 'Snapshot ref/Playwright selector to wait for, or duration in milliseconds.',
      anyOf: [selector, { type: 'integer', minimum: 0, maximum: 2_147_483_647, description: 'Duration to wait in milliseconds.' }],
    },
    timeout,
  }, ['target']),
  tool('close', 'close', 'Close a browser session and all of its tabs.'),
];
const toolsByName = new Map(tools.map(entry => [entry.definition.name, entry]));

function isRecord(value) {
  return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function matches(value, schema) {
  if (schema.anyOf) return schema.anyOf.some(option => matches(value, option));
  if (schema.type === 'integer') {
    return Number.isSafeInteger(value) && value >= schema.minimum && value <= (schema.maximum ?? Infinity);
  }
  if (typeof value === 'string' && schema.maxLength !== undefined && value.length > schema.maxLength) return false;
  return typeof value === schema.type && (!schema.enum || schema.enum.includes(value));
}

function isSafeFileUrl(parsed, root) {
  if (!root || (parsed.hostname !== '' && parsed.hostname.toLowerCase() !== 'localhost')) return false;
  let fsPath;
  try {
    fsPath = fileURLToPath(parsed);
  } catch {
    return false;
  }
  try {
    screenshotPath(fsPath, root);
    return true;
  } catch {
    return false;
  }
}

function validateUrl(value, field, allowUnsafeUrls, outputDir) {
  const isCdp = field === 'cdpUrl';
  if (isCdp && value === 'auto') return;
  const parsed = URL.parse(value);
  if (!parsed) throw new Error('Invalid URL for tool argument: ' + field);
  if (allowUnsafeUrls || parsed.protocol === 'http:' || parsed.protocol === 'https:') return;
  if (isCdp) {
    if (parsed.protocol === 'ws:' || parsed.protocol === 'wss:') return;
    throw new Error('URL scheme not allowed for ' + field + ': use http:, https:, ws:, wss:, or \'auto\'');
  }
  if (parsed.href === 'about:blank') return;
  if (parsed.protocol === 'file:') {
    if (isSafeFileUrl(parsed, outputDir)) return;
    throw new Error(
      'URL scheme not allowed for ' + field +
      ': file:// URLs are only allowed for files inside the MCP output directory ' +
      '(set BLOODWRIGHT_MCP_OUTPUT_DIR or BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS=1); otherwise use http:, https:, or about:blank',
    );
  }
  throw new Error('URL scheme not allowed for ' + field + ': use http:, https:, about:blank, or file: inside the MCP output directory');
}

function inside(root, path) {
  const subpath = relative(root, path);
  return subpath !== '..' && !subpath.startsWith('..' + sep) && !isAbsolute(subpath);
}

function canonicalPath(path) {
  try {
    return realpathSync(path);
  } catch (error) {
    if (error.code !== 'ENOENT' || dirname(path) === path || lstatSync(path, { throwIfNoEntry: false })) throw error;
    return join(canonicalPath(dirname(path)), basename(path));
  }
}

function screenshotPath(path, root) {
  const target = resolve(root, path);
  const parts = path.split(process.platform === 'win32' ? /[\\/]/ : '/');
  const validParts = process.platform !== 'win32' || relative(root, target).split(sep)
    .every(part => !/[:<>"|?*]|[. ]$/.test(part) && !/^(?:con|prn|aux|nul|com[1-9¹²³]|lpt[1-9¹²³])(?:\.|$)/i.test(part));
  const message = 'Screenshot path must be a file inside the MCP output directory';
  if (!path || path.includes('\0') || parts.includes('..') || !validParts || target === root || !inside(root, target)) {
    throw new Error(message);
  }
  const canonicalRoot = canonicalPath(root);
  const parent = canonicalPath(dirname(target));
  if (!inside(canonicalRoot, parent)) throw new Error(message);
  const output = join(parent, basename(target));
  const existing = lstatSync(output, { throwIfNoEntry: false });
  if (existing && (!existing.isFile() || existing.nlink > 1)) throw new Error(message);
  return output;
}

const argAliases = {
  selector: 'target', ref: 'target', element: 'target', locator: 'target', css: 'target',
  text: 'value', value: 'text',
  script: 'expression', code: 'expression', fn: 'expression', function: 'expression', js: 'expression',
  file: 'path', filename: 'path', output: 'path', outputPath: 'path',
  full_page: 'fullPage', tab: 'index', tabIndex: 'index',
  ms: 'target', duration: 'target', delay: 'target',
  cdp_url: 'cdpUrl', wsEndpoint: 'cdpUrl', browserURL: 'cdpUrl',
  wait_until: 'waitUntil',
};

function describeExpectedType(prop) {
  if (prop.anyOf) return 'selector/ref string or non-negative integer ms';
  if (prop.enum) return 'one of: ' + prop.enum.join(', ');
  if (prop.type === 'string') return prop.maxLength !== undefined ? `string, max ${prop.maxLength} chars` : 'string';
  if (prop.type === 'integer') return 'non-negative integer';
  return prop.type;
}

function validateArguments(args, schema) {
  if (!isRecord(args)) throw new Error('Tool arguments must be an object');
  const allowed = Object.keys(schema.properties).join(', ');
  for (const [key, value] of Object.entries(args)) {
    if (!Object.hasOwn(schema.properties, key)) {
      const candidate = argAliases[key];
      const hint = candidate && Object.hasOwn(schema.properties, candidate)
        ? `did you mean "${candidate}"? Allowed arguments: ${allowed}`
        : `allowed arguments: ${allowed}`;
      throw new Error(`Invalid tool argument: ${key} (${hint})`);
    }
    if (!matches(value, schema.properties[key])) {
      throw new Error(`Invalid tool argument: ${key} (expected ${describeExpectedType(schema.properties[key])})`);
    }
  }
  for (const key of schema.required ?? []) {
    if (!Object.hasOwn(args, key)) throw new Error('Missing required tool argument: ' + key);
  }
}

function serialize(value) {
  const ancestors = [];
  return JSON.stringify(value ?? null, function (_, item) {
    if (typeof item === 'bigint') return item.toString();
    if (!item || typeof item !== 'object') return item;
    while (ancestors.length && ancestors.at(-1) !== this) ancestors.pop();
    if (ancestors.includes(item)) return '[Circular]';
    ancestors.push(item);
    return item;
  });
}

function textResult(text) {
  return { content: [{ type: 'text', text }] };
}

async function callTool(manager, defaults, policy, params) {
  try {
    const entry = toolsByName.get(params?.name);
    if (!entry) throw new Error('Unknown tool: ' + (typeof params?.name === 'string' ? params.name : '(missing name)'));
    const { method, definition } = entry;
    const args = (params.arguments === undefined || params.arguments === null) ? {} : params.arguments;
    validateArguments(args, definition.inputSchema);
    if (args.url !== undefined) validateUrl(args.url, 'url', policy.allowUnsafeUrls, policy.outputDir);
    if (args.cdpUrl !== undefined) validateUrl(args.cdpUrl, 'cdpUrl', policy.allowUnsafeUrls, policy.outputDir);
    const options = { session: defaults.defaultSession, timeout: defaults.defaultTimeout, ...args };
    if (args.path !== undefined) options.path = screenshotPath(args.path, policy.outputDir);
    if (method === 'open') {
      options.engine ??= defaults.defaultEngine;
      options.headless ??= defaults.defaultHeadless;
      options.cdpUrl ??= defaults.defaultCdpUrl ?? (process.env.BLOODWRIGHT_CDP_URL || undefined);
    }
    const result = await manager[method](options);
    if (method === 'text') return textResult(result.text);
    if (method === 'snapshot') {
      return textResult(serialize({
        session: result.session ?? options.session ?? 'default',
        url: result.url ?? '',
        title: result.title ?? '',
        snapshot: result.text ?? '',
        snapshotIsDiff: Boolean(result.isDiff),
        snapshotChanged: result.changed ?? true,
        interactive: Boolean(result.interactive),
        refsCount: result.refsCount ?? 0,
      }));
    }
    if (method === 'screenshot') {
      if (result.base64 !== undefined) {
        return { content: [{ type: 'image', mimeType: 'image/png', data: result.base64 }] };
      }
      return textResult('Saved screenshot to ' + result.path);
    }
    if (result === undefined && (method === 'click' || method === 'fill' || method === 'type' || method === 'press' || method === 'hover')) {
      const currentUrl = typeof manager.currentUrl === 'function' ? manager.currentUrl(options.session ?? 'default') : undefined;
      return textResult(serialize({ ok: true, ...(currentUrl !== undefined ? { url: currentUrl } : {}) }));
    }
    return textResult(result === undefined ? 'OK' : serialize(result));
  } catch (error) {
    return { ...textResult(error instanceof Error ? error.message : String(error)), isError: true };
  }
}

function rpcError(id, code, message) {
  return { jsonrpc: '2.0', id, error: { code, message } };
}

function isRequest(request) {
  return isRecord(request) && request.jsonrpc === '2.0' && typeof request.method === 'string'
    && (!Object.hasOwn(request, 'id') || typeof request.id === 'string' || typeof request.id === 'number');
}

function dispatch(request, manager, defaults, policy) {
  const { id, method, params } = request;
  let result;
  switch (method) {
    case 'initialize':
      result = {
        protocolVersion: protocolVersions.includes(params?.protocolVersion)
          ? params.protocolVersion
          : protocolVersions[protocolVersions.length - 1],
        capabilities: { tools: {} },
        serverInfo: { name: 'bloodwright', version: manifest.version },
      };
      break;
    case 'notifications/initialized':
    case 'ping':
      result = {};
      break;
    case 'tools/list':
      result = { tools: tools.map(entry => entry.definition) };
      break;
    case 'tools/call':
      return callTool(manager, defaults, policy, params).then(result => ({ jsonrpc: '2.0', id, result }));
    default:
      return rpcError(id, -32601, 'Method not found');
  }
  return { jsonrpc: '2.0', id, result };
}

export function createMcpServer({
  sessionManager = new SessionManager(), defaults = {}, input = process.stdin, output = process.stdout,
} = {}) {
  const policy = {
    allowUnsafeUrls: process.env.BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS === '1',
    outputDir: resolve(process.env.BLOODWRIGHT_MCP_OUTPUT_DIR || process.cwd()),
  };
  const { promise: closed, resolve: markClosed, reject } = Promise.withResolvers();
  const buffer = Buffer.allocUnsafe(maxLineBytes);
  let buffered = 0;
  let discarding = false;
  let afterCR = false;
  let inFlight = 0;
  let closing = false;
  let finished = false;
  let failure;

  function close() {
    if (closing) return closed;
    closing = true;
    input.pause();
    input.off('data', read);
    input.off('end', end);
    output.off('drain', resume);
    void Promise.resolve().then(() => sessionManager.closeAll()).catch(error => {
      failure ??= error;
    }).then(() => new Promise(setImmediate)).then(() => {
      finished = true;
      input.off('close', close);
      input.off('error', fail);
      output.off('error', fail);
      if (failure) reject(failure);
      else markClosed();
    });
    return closed;
  }

  function fail(error) {
    failure ??= error;
    close();
  }

  function write(response) {
    if (response && !finished && !output.write(JSON.stringify(response) + '\n')) input.pause();
  }

  function resume() {
    if (!closing) input.resume();
  }

  function run(request) {
    if (!isRequest(request)) return rpcError(null, -32600, 'Invalid Request');
    if (request.id === undefined) return;
    if (inFlight === maxInFlight) {
      return rpcError(request.id, -32000, 'Too many concurrent requests');
    }
    const response = dispatch(request, sessionManager, defaults, policy);
    if (!(response instanceof Promise)) return response;
    inFlight++;
    return response.finally(() => { inFlight--; });
  }

  async function handle(line) {
    let request;
    try {
      request = JSON.parse(line);
    } catch {
      return rpcError(null, -32700, 'Parse error');
    }
    if (!Array.isArray(request)) return run(request);
    if (!request.length) return rpcError(null, -32600, 'Invalid Request');
    if (request.length > maxBatchSize) return rpcError(null, -32600, 'Batch exceeds ' + maxBatchSize + ' requests');
    const responses = (await Promise.all(request.map(run))).filter(Boolean);
    if (responses.length) return responses;
  }

  function line() {
    if (!discarding) void handle(buffer.toString('utf8', 0, buffered)).then(write).catch(fail);
    buffered = 0;
    discarding = false;
  }

  function read(chunk) {
    const bytes = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    let start = 0;
    for (let offset = 0; offset < bytes.length; offset++) {
      const byte = bytes[offset];
      if (byte === 13 || byte === 10) {
        append(bytes, start, offset);
        if (!(afterCR && byte === 10)) line();
        start = offset + 1;
      }
      afterCR = byte === 13;
    }
    append(bytes, start, bytes.length);
  }

  function append(bytes, start, end) {
    if (discarding) return;
    const length = end - start;
    if (buffered + length > maxLineBytes) {
      discarding = true;
      buffered = 0;
      write(rpcError(null, -32600, 'JSON-RPC line exceeds 1 MiB'));
      return;
    }
    bytes.copy(buffer, buffered, start, end);
    buffered += length;
  }

  function end() {
    if (buffered) line();
    close();
  }

  input.on('data', read);
  input.once('end', end);
  input.on('error', fail);
  input.once('close', close);
  output.on('drain', resume);
  output.on('error', fail);
  return { closed, close };
}

export function startMcpServer(options) {
  const server = createMcpServer(options);
  const stop = () => { server.close(); };
  const removeSignals = () => {
    process.off('SIGINT', stop);
    process.off('SIGTERM', stop);
  };
  process.once('SIGINT', stop);
  process.once('SIGTERM', stop);
  void server.closed.then(removeSignals, removeSignals);
  return server;
}
