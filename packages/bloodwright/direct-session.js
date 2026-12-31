import { EventEmitter } from 'node:events';
import { mkdir, writeFile } from 'node:fs/promises';
import { dirname } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { launchDirect } from './direct.js';
import { operationTimeout } from './launcher.js';

function deadline(timeout) {
  const milliseconds = operationTimeout(timeout);
  return milliseconds ? performance.now() + milliseconds : Infinity;
}

function evaluated({ result, exceptionDetails }) {
  if (exceptionDetails) {
    throw new Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
  }
  const special = result.unserializableValue;
  if (special?.endsWith('n')) return BigInt(special.slice(0, -1));
  if (special !== undefined) return Number(special);
  return result.value;
}

class DirectContext {
  #pages = new Map();

  constructor(client, id) {
    this.client = client;
    this.id = id;
  }

  add(targetId) {
    if (!this.#pages.has(targetId)) this.#pages.set(targetId, new DirectPage(this.client, targetId));
    return this.#pages.get(targetId);
  }

  remove(targetId) {
    this.#pages.get(targetId)?.dispose();
    this.#pages.delete(targetId);
  }

  pages() {
    return [...this.#pages.values()];
  }

  async newPage() {
    const params = this.id !== undefined ? { url: 'about:blank', browserContextId: this.id } : { url: 'about:blank' };
    const { targetId } = await this.client.send('Target.createTarget', params);
    return this.add(targetId);
  }

  newCDPSession(page) {
    return page;
  }
}

export async function launchDirectSession(options = {}) {
  const launchOpts = (options.engine === 'blood' && options.cdpUrl === undefined && options.ignoreDefaultArgs !== true
    && !(options.args ?? []).includes('--no-startup-window'))
    ? { ...options, args: [...(options.args ?? []), '--no-startup-window'] }
    : options;
  const client = await launchDirect(launchOpts);
  const browser = new EventEmitter();
  let context;
  client.once('disconnect', () => {
    for (const page of context?.pages() ?? []) page.dispose();
    browser.emit('disconnected');
  });
  client.on('event', ({ method, params }) => {
    if (method === 'Target.targetCreated' && context
        && (context.id === undefined || params.targetInfo.browserContextId === context.id)
        && params.targetInfo.type === 'page') context.add(params.targetInfo.targetId);
    if (method === 'Target.targetDestroyed') context?.remove(params.targetId);
  });
  browser.defaultContext = async () => {
    context = new DirectContext(client, undefined);
    await client.send('Target.setDiscoverTargets', { discover: true });
    return context;
  };
  browser.newContext = async () => {
    const { browserContextId } = await client.send('Target.createBrowserContext', { disposeOnDetach: true });
    context = new DirectContext(client, browserContextId);
    await client.send('Target.setDiscoverTargets', { discover: true });
    return context;
  };
  browser.close = () => client.close();
  return browser;
}

export class DirectPage extends EventEmitter {
  #session;
  #frame = {};
  #frameId;
  #url = 'about:blank';
  #lifetime = new AbortController();
  #visitedOrigins = new Set();
  #sawSubframe = false;
  #sessionIdValue;

  constructor(client, targetId) {
    super();
    this.client = client;
    this.targetId = targetId;
    this.keyboard = { press: key => this.press(key) };
  }

  #bindEvents(sessionId) {
    const onEvent = message => {
      if (message.sessionId !== sessionId) return;
      const { method, params } = message;
      if (method === 'Page.javascriptDialogOpening') {
        const listeners = this.rawListeners('dialog');
        if (listeners.length > 0) {
          let handled = false;
          const handle = async (accept, promptText) => {
            if (handled) throw new Error('Cannot handle dialog which is already handled!');
            handled = true;
            if (this.isClosed()) return;
            const req = { accept };
            if (accept && promptText !== undefined) req.promptText = String(promptText);
            try {
              await this.client.send('Page.handleJavaScriptDialog', req, sessionId);
            } catch (error) {
              if (!this.isClosed()) throw error;
            }
          };
          const dialog = {
            type: () => params.type,
            message: () => params.message ?? '',
            defaultValue: () => params.defaultPrompt ?? '',
            accept: promptText => handle(true, promptText),
            dismiss: () => handle(false),
          };
          // Remove exact once() wrappers synchronously before dispatching asynchronously
          const toCall = listeners.map(fn => {
            if (typeof fn.listener === 'function') {
              this.off('dialog', fn);
              return fn.listener;
            }
            return fn;
          });
          // Dispatch asynchronously so a throwing listener never aborts CDP frame parsing or skips 'protocol'.
          // Only auto-dismiss if a listener actually threw/rejected without handling (preserves events.once & deferred accept).
          queueMicrotask(() => {
            const pending = [];
            let failed = false;
            for (const fn of toCall) {
              try {
                const ret = fn.call(this, dialog);
                if (ret && typeof ret.then === 'function') {
                  pending.push(Promise.resolve(ret).catch(() => { failed = true; }));
                }
              } catch {
                failed = true;
              }
            }
            Promise.all(pending).then(() => {
              if (failed && !handled && !this.isClosed()) {
                const accept = params.type === 'beforeunload';
                void handle(accept).catch(() => {});
              }
            });
          });
        } else {
          const accept = params.type === 'beforeunload';
          void this.client.send('Page.handleJavaScriptDialog', { accept }, sessionId).catch(() => {});
        }
      }
      if (method === 'Page.frameNavigated') {
        const frameUrl = params.frame?.url;
        if (typeof frameUrl === 'string') {
          const m = /^(https?:\/\/[^/?#]+)/i.exec(frameUrl);
          if (m) this.#visitedOrigins.add(m[1].toLowerCase());
        }
        if (params.frame.parentId) {
          this.#sawSubframe = true;
        } else {
          this.#frameId = params.frame.id;
          this.#url = params.frame.url + (params.frame.urlFragment ?? '');
          this.emit('framenavigated', this.#frame);
        }
      }
      if (method === 'Page.navigatedWithinDocument' && params.frameId === this.#frameId) {
        this.#url = params.url;
        this.emit('framenavigated', this.#frame);
      }
      this.emit('protocol', method, params);
    };
    this.client.on('event', onEvent);
    this.#lifetime.signal.addEventListener('abort', () => this.client.off('event', onEvent), { once: true });
  }

  async #attach(commands = []) {
    const { sessionId } = await this.client.send('Target.attachToTarget', { targetId: this.targetId, flatten: true });
    if (this.isClosed()) throw new Error('Tab is closed');
    this.#sessionIdValue = sessionId;
    this.#bindEvents(sessionId);
    // Pipeline all initial Page setup commands in a single coalesced transport write (CDP preserves FIFO order per session).
    const batch = [
      ['Page.enable', {}, sessionId],
      ['Page.setLifecycleEventsEnabled', { enabled: true }, sessionId],
      ['Page.getFrameTree', {}, sessionId],
      ...commands.map(([method, params]) => [method, params, sessionId]),
    ];
    const [, , { frameTree: { frame } }] = await this.#clientSendBatch(batch);
    this.#frameId = frame.id;
    this.#url = frame.url + (frame.urlFragment ?? '');
    return sessionId;
  }

  attachExisting(sessionId, frameId, url = 'about:blank') {
    this.#sessionIdValue = sessionId;
    this.#frameId = frameId;
    this.#url = url;
    this.#bindEvents(sessionId);
    this.#session = Promise.resolve(sessionId);
  }

  sessionInfo() {
    return {
      sessionId: this.#sessionIdValue,
      frameId: this.#frameId,
      origins: [...this.#visitedOrigins],
      sawSubframe: this.#sawSubframe,
    };
  }

  async attach(commands = []) {
    if (this.isClosed()) throw new Error('Tab is closed');
    return this.#session ??= this.#attach(commands);
  }

  #clientSendBatch(commands) {
    if (typeof this.client.sendBatch === 'function') return this.client.sendBatch(commands);
    return Promise.all(commands.map(([method, params, sessionId]) => this.client.send(method, params, sessionId)));
  }

  async send(method, params) {
    return this.client.send(method, params, await this.attach());
  }

  async sendBatch(commands) {
    if (!commands.length) return [];
    const sessionId = await this.attach();
    return this.#clientSendBatch(commands.map(([method, params]) => [method, params, sessionId]));
  }

  mainFrame() { return this.#frame; }
  isClosed() { return this.#lifetime.signal.aborted; }
  dispose() { this.#lifetime.abort(new Error('Tab is closed')); }
  url() { return this.#url; }

  async close() {
    await this.client.send('Target.closeTarget', { targetId: this.targetId });
    this.dispose();
  }

  bringToFront() { return this.send('Page.bringToFront'); }

  async evaluate(expression) {
    // Evaluate expression STRICTLY ONCE: primitives return directly in 1 RTT without objectId;
    // objects serialize via ancestor-tracking JSON serializer to handle circular refs & BigInt safely.
    const response = await this.send('Runtime.evaluate', { expression, awaitPromise: true });
    const value = evaluated(response);
    const objectId = response.result.objectId;
    if (!objectId) return value;
    try {
      const json = evaluated(await this.send('Runtime.callFunctionOn', {
        objectId, returnByValue: true,
        functionDeclaration: function () {
          const ancestors = [];
          const prep = v => (v instanceof Error) ? { name: v.name, message: v.message, stack: v.stack } : v;
          return JSON.stringify(prep(this), function (_, item) {
            if (typeof item === 'bigint') return item.toString();
            if (item instanceof Error) return { name: item.name, message: item.message, stack: item.stack };
            if (!item || typeof item !== 'object') return item;
            while (ancestors.length && ancestors.at(-1) !== this) ancestors.pop();
            if (ancestors.includes(item)) return '[Circular]';
            ancestors.push(item);
            return item;
          });
        }.toString(),
      }));
      return json === undefined ? undefined : JSON.parse(json);
    } finally {
      void this.release(objectId);
    }
  }

  title() { return this.evaluate('document.title'); }

  async #navigate(action, timeout, waitUntil = 'load') {
    const milliseconds = operationTimeout(timeout);
    await this.attach();
    const signal = milliseconds
      ? AbortSignal.any([this.#lifetime.signal, AbortSignal.timeout(milliseconds)])
      : this.#lifetime.signal;
    const readyEvents = waitUntil === 'domcontentloaded'
      ? new Set(['DOMContentLoaded', 'load'])
      : waitUntil === 'commit'
        ? new Set(['commit', 'DOMContentLoaded', 'load'])
        : new Set(['load']);
    let matches = () => false;
    const events = [];
    const { promise, resolve, reject } = Promise.withResolvers();
    void promise.catch(() => {});
    const onProtocol = (method, params) => {
      if ((params?.frameId ?? params?.frame?.id) !== this.#frameId) return;
      if (waitUntil === 'commit' && method === 'Page.frameNavigated') {
        if (matches(method, params)) resolve();
        else events.push([method, params]);
        return;
      }
      if (method !== 'Page.navigatedWithinDocument'
          && !(method === 'Page.lifecycleEvent' && readyEvents.has(params.name))
          && !(method === 'Page.frameNavigated' && params.type === 'BackForwardCacheRestore')) return;
      if (matches(method, params)) resolve();
      else events.push([method, params]);
    };
    const onAbort = () => reject(signal.reason);
    this.on('protocol', onProtocol);
    signal.addEventListener('abort', onAbort, { once: true });
    try {
      signal.throwIfAborted();
      const navigation = await action();
      if (navigation?.errorText) throw new Error(navigation.errorText);
      if (navigation?.isDownload) throw new Error('Navigation started a download');
      matches = navigation === undefined
        ? () => true
        : (method, params) => navigation.loaderId
          ? (waitUntil === 'commit' && method === 'Page.frameNavigated' && params.frame?.loaderId === navigation.loaderId)
            || (method === 'Page.lifecycleEvent' && params.loaderId === navigation.loaderId)
          : method === 'Page.navigatedWithinDocument';
      if (!events.some(args => matches(...args))) await promise;
    } finally {
      signal.removeEventListener('abort', onAbort);
      this.off('protocol', onProtocol);
    }
  }

  goto(url, { timeout, waitUntil } = {}) {
    return this.#navigate(() => this.send('Page.navigate', { url }), timeout, waitUntil);
  }

  reload({ timeout, waitUntil } = {}) {
    return this.#navigate(async () => { await this.send('Page.reload'); }, timeout, waitUntil);
  }

  async #history(offset, timeout) {
    const { currentIndex, entries } = await this.send('Page.getNavigationHistory');
    const entry = entries[currentIndex + offset];
    if (entry) await this.#navigate(async () => {
      await this.send('Page.navigateToHistoryEntry', { entryId: entry.id });
    }, timeout);
  }

  goBack({ timeout } = {}) { return this.#history(-1, timeout); }
  goForward({ timeout } = {}) { return this.#history(1, timeout); }

  async screenshot({ path, fullPage }) {
    const params = { format: 'png' };
    if (fullPage) {
      const { cssContentSize } = await this.send('Page.getLayoutMetrics');
      params.clip = { x: 0, y: 0, width: cssContentSize.width, height: cssContentSize.height, scale: 1 };
      params.captureBeyondViewport = true;
    }
    const { data } = await this.send('Page.captureScreenshot', params);
    const png = Buffer.from(data, 'base64');
    if (path !== undefined) {
      await mkdir(dirname(path), { recursive: true });
      await writeFile(path, png);
    }
    return png;
  }

  locator(selector) {
    return new DirectSelector(this, selector);
  }

  async withRef(backendNodeId, operation) {
    const { object: { objectId } } = await this.send('DOM.resolveNode', { backendNodeId });
    try {
      return await operation(new DirectElement(this, () => objectId), true);
    } finally {
      void this.release(objectId);
    }
  }

  release(objectId) {
    return this.send('Runtime.releaseObject', { objectId }).catch(() => {});
  }

  async press(chord) {
    const modifiers = { Alt: 1, Control: 2, ControlOrMeta: process.platform === 'darwin' ? 4 : 2, Meta: 4, Shift: 8 };
    const parts = chord === '+' ? ['+'] : chord.replace(/\+\+$/, '+PLUS').split('+');
    const key = parts.pop().replace(/^PLUS$/, '+');
    let mask = 0;
    for (const part of parts) {
      if (!Object.hasOwn(modifiers, part)) throw new Error('Unknown key modifier: ' + part);
      mask |= modifiers[part];
    }
    const codes = {
      Backspace: 8, Tab: 9, Enter: 13, Shift: 16, Control: 17, Alt: 18, Escape: 27, ' ': 32,
      PageUp: 33, PageDown: 34, End: 35, Home: 36, ArrowLeft: 37, ArrowUp: 38, ArrowRight: 39,
      ArrowDown: 40, Insert: 45, Delete: 46, Meta: 91,
    };
    const punctuation = {
      ')': 48, '!': 49, '@': 50, '#': 51, '$': 52, '%': 53, '^': 54, '&': 55, '*': 56, '(': 57,
      ';': 186, ':': 186, '=': 187, '+': 187, ',': 188, '<': 188, '-': 189, '_': 189,
      '.': 190, '>': 190, '/': 191, '?': 191, '`': 192, '~': 192,
      '[': 219, '{': 219, '\\': 220, '|': 220, ']': 221, '}': 221, "'": 222, '"': 222,
    };
    const keyCodes = {
      Backspace: 'Backspace', Tab: 'Tab', Enter: 'Enter', Shift: 'ShiftLeft', Control: 'ControlLeft',
      Alt: 'AltLeft', Escape: 'Escape', ' ': 'Space', PageUp: 'PageUp', PageDown: 'PageDown',
      End: 'End', Home: 'Home', ArrowLeft: 'ArrowLeft', ArrowUp: 'ArrowUp', ArrowRight: 'ArrowRight',
      ArrowDown: 'ArrowDown', Insert: 'Insert', Delete: 'Delete', Meta: 'MetaLeft',
    };
    const punctuationCodes = {
      ')': 'Digit0', '!': 'Digit1', '@': 'Digit2', '#': 'Digit3', '$': 'Digit4', '%': 'Digit5',
      '^': 'Digit6', '&': 'Digit7', '*': 'Digit8', '(': 'Digit9',
      ';': 'Semicolon', ':': 'Semicolon', '=': 'Equal', '+': 'Equal', ',': 'Comma', '<': 'Comma',
      '-': 'Minus', '_': 'Minus', '.': 'Period', '>': 'Period', '/': 'Slash', '?': 'Slash',
      '`': 'Backquote', '~': 'Backquote', '[': 'BracketLeft', '{': 'BracketLeft',
      '\\': 'Backslash', '|': 'Backslash', ']': 'BracketRight', '}': 'BracketRight',
      "'": 'Quote', '"': 'Quote',
    };
    const rawKey = key === 'Space' ? ' ' : key;
    let value = rawKey;
    let forcedCode = null;
    if (/^Key([A-Z])$/.test(rawKey)) {
      forcedCode = rawKey;
      const ch = rawKey[3];
      value = (mask & 8) ? ch : ch.toLowerCase();
    } else if (/^Digit([0-9])$/.test(rawKey)) {
      forcedCode = rawKey;
      const d = rawKey[5];
      const shifted = ')!@#$%^&*(';
      value = (mask & 8) ? shifted[Number(d)] : d;
    } else if (/^Numpad([0-9])$/.test(rawKey)) {
      forcedCode = rawKey;
      value = rawKey[6];
    } else if (mask & 8 && /^[a-z]$/.test(rawKey)) {
      value = rawKey.toUpperCase();
    }
    const char = [...value].length === 1;
    const namedVirtualKey = Object.hasOwn(codes, value) ? codes[value]
      : /^F(?:[1-9]|1[0-2])$/.test(value) ? 111 + Number(value.slice(1)) : 0;
    const charVirtualKey = Object.hasOwn(punctuation, value) ? punctuation[value]
      : /^[a-zA-Z0-9]$/.test(value) ? value.toUpperCase().charCodeAt(0) : 0;
    if (!namedVirtualKey && !char) throw new Error('Unknown key: ' + key);
    const virtualKey = namedVirtualKey || charVirtualKey;
    const keyCode = forcedCode ?? (Object.hasOwn(keyCodes, value) ? keyCodes[value]
      : /^F(?:[1-9]|1[0-2])$/.test(value) ? value
      : /^[a-zA-Z]$/.test(value) ? 'Key' + value.toUpperCase()
      : /^[0-9]$/.test(value) ? 'Digit' + value : punctuationCodes[value]);
    const text = !(mask & 7) ? char ? value : value === 'Enter' ? '\r' : undefined : undefined;
    const params = { key: value, modifiers: mask, windowsVirtualKeyCode: virtualKey };
    if (keyCode) params.code = keyCode;
    // Pipeline keyDown + keyUp in one coalesced transport write (CDP preserves FIFO ordering per session).
    await this.sendBatch([
      ['Input.dispatchKeyEvent', { ...params, type: text ? 'keyDown' : 'rawKeyDown', text }],
      ['Input.dispatchKeyEvent', { ...params, type: 'keyUp' }],
    ]);
  }
}

// Playwright-compatible in-page selector resolver for DirectSelector (supports CSS,
// text=, role=role[name="..."], :has-text(...), xpath=, bare // and .., css=, nth=, visible=, and >> chaining).
const pwQueryHelper = `function __bwQuery(root, raw) {
  const norm = s => String(s ?? '').replace(/\\s+/g, ' ').trim();
  const splitChain = s => {
    const out = []; let cur = '', q = '', esc = false;
    for (let i = 0; i < s.length; i++) {
      const ch = s[i];
      if (esc) { cur += ch; esc = false; continue; }
      if (ch === '\\\\') { cur += ch; esc = true; continue; }
      if (q) { cur += ch; if (ch === q) q = ''; continue; }
      if (ch === '"' || ch === "'") { cur += ch; q = ch; continue; }
      if (ch === '>' && s[i + 1] === '>') { out.push(cur.trim()); cur = ''; i++; continue; }
      cur += ch;
    }
    if (cur.trim()) out.push(cur.trim());
    return out;
  };
  const accName = el => {
    const lb = el.getAttribute('aria-labelledby');
    if (lb) {
      const t = lb.trim().split(/\\s+/).map(id => document.getElementById(id)?.textContent || '').join(' ');
      if (norm(t)) return norm(t);
    }
    const al = el.getAttribute('aria-label');
    if (al !== null && norm(al)) return norm(al);
    if (el.id) {
      const lf = document.querySelector('label[for="' + CSS.escape(el.id) + '"]');
      if (lf && norm(lf.textContent)) return norm(lf.textContent);
    }
    const cl = el.closest('label');
    if (cl && norm(cl.textContent)) return norm(cl.textContent);
    if (el.tagName === 'IMG' || el.tagName === 'AREA') {
      const alt = el.getAttribute('alt');
      if (alt !== null) return norm(alt);
    }
    if (el.tagName === 'INPUT' && /^(button|submit|reset)$/i.test(el.type)) {
      if (el.value) return norm(el.value);
    }
    const tc = norm(el.innerText ?? el.textContent ?? '');
    if (tc) return tc;
    return norm(el.getAttribute('title') || el.getAttribute('placeholder') || el.value || '');
  };
  const elemText = el => {
    if (el.tagName === 'INPUT' && /^(button|submit|reset)$/i.test(el.type)) return norm(el.value || '');
    return norm(el.innerText ?? el.textContent ?? '');
  };
  const roleMap = {
    button: 'button, [role="button"], input[type="button"], input[type="submit"], input[type="reset"]',
    link: 'a[href], area[href], [role="link"]',
    textbox: 'input:not([type]), input[type="text"], input[type="email"], input[type="url"], input[type="tel"], input[type="password"], textarea, [role="textbox"]',
    searchbox: 'input[type="search"], [role="searchbox"]',
    checkbox: 'input[type="checkbox"], [role="checkbox"]',
    radio: 'input[type="radio"], [role="radio"]',
    combobox: 'select:not([multiple]), [role="combobox"]',
    listbox: 'select[multiple], [role="listbox"]',
    option: 'option, [role="option"]',
    menuitem: '[role="menuitem"]',
    tab: '[role="tab"]',
    switch: '[role="switch"]',
    slider: 'input[type="range"], [role="slider"]',
    spinbutton: 'input[type="number"], [role="spinbutton"]',
    heading: 'h1, h2, h3, h4, h5, h6, [role="heading"]',
    img: 'img, svg[role="img"], [role="img"]',
    list: 'ul, ol, [role="list"]',
    listitem: 'li, [role="listitem"]',
    table: 'table, [role="table"]',
    row: 'tr, [role="row"]',
    cell: 'td, [role="cell"]',
    columnheader: 'th, [role="columnheader"]',
    navigation: 'nav, [role="navigation"]',
    main: 'main, [role="main"]',
    form: 'form, [role="form"]',
    region: 'section[aria-label], section[aria-labelledby], [role="region"]',
    dialog: 'dialog, [role="dialog"]',
    alert: '[role="alert"]',
    status: 'output, [role="status"]',
    article: 'article, [role="article"]',
    banner: 'header, [role="banner"]',
    complementary: 'aside, [role="complementary"]',
    contentinfo: 'footer, [role="contentinfo"]',
    paragraph: 'p, [role="paragraph"]',
    separator: 'hr, [role="separator"]',
  };
  const matchCssHasText = (sc, expr) => {
    const idx = expr.indexOf(':has-text(');
    if (idx === -1) return [...sc.querySelectorAll(expr)];
    let depth = 0, q = '', end = -1;
    for (let i = idx + 10; i < expr.length; i++) {
      const c = expr[i];
      if (q) { if (c === q && expr[i - 1] !== '\\\\') q = ''; continue; }
      if (c === '"' || c === "'") { q = c; continue; }
      if (c === '(') depth++;
      else if (c === ')') { if (depth === 0) { end = i; break; } depth--; }
    }
    if (end === -1) return [];
    const base = expr.slice(0, idx).trim() || '*';
    let needle = expr.slice(idx + 10, end).trim();
    if ((needle.startsWith('"') && needle.endsWith('"')) || (needle.startsWith("'") && needle.endsWith("'"))) {
      needle = needle.slice(1, -1);
    }
    const nl = norm(needle).toLowerCase();
    const rest = expr.slice(end + 1).trim();
    const matched = [...sc.querySelectorAll(base)].filter(el => elemText(el).toLowerCase().includes(nl));
    if (!rest) return matched;
    const out = [];
    for (const el of matched) {
      for (const sub of matchCssHasText(el, rest)) out.push(sub);
    }
    return out;
  };
  const parts = splitChain(raw);
  let scopes = [root];
  for (const step of parts) {
    if (step.startsWith('nth=')) {
      const n = Number(step.slice(4));
      const picked = Number.isInteger(n) ? scopes[n < 0 ? scopes.length + n : n] : undefined;
      scopes = picked ? [picked] : [];
      continue;
    }
    if (step === 'visible=true' || step === 'visible=false') {
      const want = step === 'visible=true';
      scopes = scopes.filter(el => {
        if (!el || !el.getBoundingClientRect) return false;
        const r = el.getBoundingClientRect();
        const vis = Boolean(r.width && r.height && getComputedStyle(el).visibility === 'visible');
        return vis === want;
      });
      continue;
    }
    const next = [];
    const seen = new Set();
    const push = el => { if (el && !seen.has(el)) { seen.add(el); next.push(el); } };
    for (const sc of scopes) {
      if (step.startsWith('xpath=') || step.startsWith('//') || step.startsWith('..')) {
        const xp = step.startsWith('xpath=') ? step.slice(6) : step;
        const it = document.evaluate(xp, sc, null, XPathResult.ORDERED_NODE_SNAPSHOT_TYPE, null);
        for (let i = 0; i < it.snapshotLength; i++) push(it.snapshotItem(i));
      } else if (step.startsWith('text=')) {
        let q = step.slice(5).trim();
        const exact = (q.startsWith('"') && q.endsWith('"')) || (q.startsWith("'") && q.endsWith("'"));
        if (exact) q = q.slice(1, -1);
        const qn = norm(q), ql = qn.toLowerCase();
        for (const el of sc.querySelectorAll('*')) {
          if (el.tagName === 'SCRIPT' || el.tagName === 'STYLE') continue;
          const t = elemText(el);
          const hit = exact ? t === qn : t.toLowerCase().includes(ql);
          if (hit) {
            let childHit = false;
            for (const c of el.children) {
              const ct = elemText(c);
              if (exact ? ct === qn : ct.toLowerCase().includes(ql)) { childHit = true; break; }
            }
            if (!childHit) push(el);
          }
        }
      } else if (step.startsWith('role=')) {
        const m = /^role=([a-z]+)(?:\\[(.*)\\])?$/i.exec(step);
        if (m) {
          const wantRole = m[1].toLowerCase();
          const attrs = m[2] || '';
          const nm = /name=(?:"([^"]*)"|'([^']*)')/i.exec(attrs);
          const wantName = nm ? norm(nm[1] ?? nm[2]) : undefined;
          const exactName = /\\bexact=true\\b/i.test(attrs) || (nm && /name="[^"]*"i/.test(attrs) ? false : false);
          const cand = sc.querySelectorAll(roleMap[wantRole] || ('[role="' + wantRole + '"]'));
          for (const el of cand) {
            if (wantName === undefined) { push(el); continue; }
            const lbl = accName(el);
            if (exactName ? lbl === wantName : lbl.toLowerCase().includes(wantName.toLowerCase())) push(el);
          }
        }
      } else if (step.includes(':has-text(')) {
        for (const el of matchCssHasText(sc, step)) push(el);
      } else {
        const css = step.startsWith('css=') ? step.slice(4) : step;
        for (const el of sc.querySelectorAll(css)) push(el);
      }
    }
    scopes = next;
  }
  return scopes;
}`;

// Fast single-round-trip CSS / Playwright selector target: eliminates objectId allocation,
// DOM.scrollIntoViewIfNeeded, DOM.getContentQuads, and Runtime.releaseObject round-trips!
class DirectSelector {
  constructor(page, selector) {
    this.page = page;
    this.selector = selector;
    this.isPlainCss = !/(?:^|>>\s*)(?:text=|role=|xpath=|css=|nth=|visible=|\/\/|\.\.)|:has-text\(|>>/.test(selector);
  }

  async #evalCheck(state, bodySrc, timeout) {
    const until = deadline(timeout);
    const lookup = this.isPlainCss
      ? `const matches = document.querySelectorAll(${JSON.stringify(this.selector)});`
      : `${pwQueryHelper}\n      const matches = __bwQuery(document, ${JSON.stringify(this.selector)});`;
    const expr = `(() => {
      ${lookup}
      if (matches.length > 1) throw new Error('CSS selector matched multiple elements');
      const el = matches[0];
      if (!el || !el.isConnected) return { ready: false };
      const state = ${JSON.stringify(state)};
      if (state !== 'attached') {
        const rect = el.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(el).visibility !== 'visible') return { ready: false };
        if (state === 'enabled' && (el.matches(':disabled') || el.closest('[aria-disabled="true"]'))) return { ready: false };
      }
      ${bodySrc}
    })()`;
    let wait = 8;
    while (true) {
      const response = await this.page.send('Runtime.evaluate', { expression: expr, returnByValue: true });
      const res = evaluated(response);
      if (res && res.ready) return res;
      if (res === undefined && response.result?.objectId) {
        return { ready: true, objectId: response.result.objectId };
      }
      if (performance.now() >= until) throw new Error('Timed out waiting for target to be ' + state);
      await delay(Math.min(wait, until - performance.now()));
      if (wait < 40) wait = Math.min(40, wait * 2);
    }
  }

  async click({ timeout } = {}) {
    const { x, y } = await this.#evalCheck('enabled', `
      const __deepHit = (doc, px, py) => {
        let h = doc.elementFromPoint(px, py), g = 0;
        while (h && h.shadowRoot && g++ < 16) {
          const inner = h.shadowRoot.elementFromPoint(px, py);
          if (!inner || inner === h) break;
          h = inner;
        }
        return h;
      };
      const __containsDeep = (anc, node) => {
        let cur = node;
        while (cur) {
          if (cur === anc) return true;
          cur = cur.parentNode || (cur.getRootNode && cur.getRootNode().host) || null;
        }
        return false;
      };
      el.scrollIntoView({ block: 'center', inline: 'center' });
      const r = el.getBoundingClientRect();
      if (!r.width || !r.height) return { ready: false, reason: 'Target has no visible content' };
      const x = r.left + r.width / 2, y = r.top + r.height / 2;
      const hit = __deepHit(el.ownerDocument, x, y);
      if (hit !== el && !__containsDeep(el, hit)) return { ready: false, reason: 'Cannot click target: another element obscures it' };
      return { ready: true, x, y };
    `, timeout);
    await Promise.all([
      this.page.send('Input.dispatchMouseEvent', { x, y, type: 'mouseMoved' }),
      this.page.send('Input.dispatchMouseEvent', { x, y, type: 'mousePressed', button: 'left', clickCount: 1 }),
      this.page.send('Input.dispatchMouseEvent', { x, y, type: 'mouseReleased', button: 'left', clickCount: 1 }),
    ]);
  }

  async hover({ timeout } = {}) {
    const { x, y } = await this.#evalCheck('visible', `
      el.scrollIntoView({ block: 'center', inline: 'center' });
      const r = el.getBoundingClientRect();
      if (!r.width || !r.height) return { ready: false, reason: 'Target has no visible content' };
      return { ready: true, x: r.left + r.width / 2, y: r.top + r.height / 2 };
    `, timeout);
    await this.page.send('Input.dispatchMouseEvent', { x, y, type: 'mouseMoved' });
  }

  async fill(value, { timeout } = {}) {
    const { directSet } = await this.#evalCheck('enabled', `
      const val = ${JSON.stringify(value)};
      const isText = el.isContentEditable || el.matches('textarea, input:not([type]), input:is([type=text], [type=search], [type=url], [type=tel], [type=email], [type=password], [type=number])');
      const isDirect = !isText && el.matches('input:is([type=date], [type=time], [type=datetime-local], [type=month], [type=week], [type=color], [type=range])');
      if (!isText && !isDirect) throw new Error('Target is not an editable text field');
      if (el.readOnly) return { ready: false, reason: 'Element is readonly' };
      const isNum = el.localName === 'input' && (el.getAttribute('type') || '').toLowerCase() === 'number';
      if (isNum && val !== '' && !/^[+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]?\\d+)?$/.test(val)) {
        throw new Error('Cannot type text into input[type=number]');
      }
      el.focus();
      if (isDirect || isNum) {
        const win = el.ownerDocument.defaultView || window;
        const desc = Object.getOwnPropertyDescriptor(win.HTMLInputElement.prototype, 'value');
        if (desc && desc.set) desc.set.call(el, val); else el.value = val;
        el.dispatchEvent(new Event('input', { bubbles: true, composed: true }));
        el.dispatchEvent(new Event('change', { bubbles: true }));
        return { ready: true, directSet: true };
      }
      if (el.isContentEditable) {
        const doc = el.ownerDocument;
        const range = doc.createRange();
        range.selectNodeContents(el);
        const sel = doc.defaultView.getSelection();
        sel.removeAllRanges();
        sel.addRange(range);
      } else el.select();
      return { ready: true, directSet: false };
    `, timeout);
    if (directSet) return;
    if (value) await this.page.send('Input.insertText', { text: value });
    else await this.page.press('Delete');
  }

  async pressSequentially(text, { timeout } = {}) {
    await this.#evalCheck('enabled', `el.focus(); return { ready: true };`, timeout);
    // Pipeline every keyDown/keyUp in a single burst (CDP preserves FIFO order per session!)
    const ops = [];
    for (const char of text) {
      const key = char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char;
      ops.push(this.page.press(key));
    }
    await Promise.all(ops);
  }

  type(text, options) { return this.pressSequentially(text, options); }

  async press(key, { timeout } = {}) {
    await this.#evalCheck('enabled', `el.focus(); return { ready: true };`, timeout);
    await this.page.press(key);
  }

  async selectOption(value, { timeout } = {}) {
    const { selected } = await this.#evalCheck('enabled', `
      if (el.localName !== 'select') throw new Error('Target is not a select element');
      const v = ${JSON.stringify(value)};
      const option = [...el.options].find(o => o.value === v && !o.disabled && !o.closest('optgroup')?.disabled);
      if (!option) throw new Error('No enabled option with value: ' + v);
      el.selectedIndex = option.index;
      el.dispatchEvent(new Event('input', { bubbles: true, composed: true }));
      el.dispatchEvent(new Event('change', { bubbles: true }));
      return { ready: true, selected: [el.value] };
    `, timeout);
    return selected;
  }

  async innerText({ timeout } = {}) {
    const { text } = await this.#evalCheck('attached', `return { ready: true, text: el.innerText ?? el.textContent };`, timeout);
    return text;
  }

  async waitFor({ timeout } = {}) {
    await this.#evalCheck('visible', `return { ready: true };`, timeout);
  }
  waitForElementState(_, options) { return this.waitFor(options); }
}

class DirectElement {
  constructor(page, resolveObject, release = false) {
    this.page = page;
    this.resolveObject = resolveObject;
    this.release = release;
  }

  async #call(objectId, fn, ...args) {
    return evaluated(await this.page.send('Runtime.callFunctionOn', {
      objectId, functionDeclaration: fn.toString(), arguments: args.map(value => ({ value })), returnByValue: true,
    }));
  }

  async #use(action, timeout, state = 'visible') {
    const until = deadline(timeout);
    let wait = 8;
    while (true) {
      const id = await this.resolveObject();
      if (id) {
        try {
          const result = await action(id, state);
          if (result !== undefined) return result;
        } finally {
          if (this.release) void this.page.release(id);
        }
      }
      if (performance.now() >= until) throw new Error('Timed out waiting for target to be ' + state);
      await delay(Math.min(wait, until - performance.now()));
      if (wait < 40) wait = Math.min(40, wait * 2);
    }
  }

  click({ timeout } = {}) {
    return this.#use(async (id, state) => {
      const res = await this.#call(id, function (st) {
        if (!this.isConnected) return null;
        const rect = this.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return null;
        if (st === 'enabled' && (this.matches(':disabled') || this.closest('[aria-disabled="true"]'))) return null;
        this.scrollIntoView({ block: 'nearest', inline: 'nearest' });
        const r = this.getBoundingClientRect();
        if (!r.width || !r.height) throw new Error('Target has no visible content');
        const x = r.left + r.width / 2, y = r.top + r.height / 2;
        const hit = this.ownerDocument.elementFromPoint(x, y);
        if (hit !== this && !this.contains(hit)) throw new Error('Cannot click target: another element obscures it');
        return { x, y };
      }, state);
      if (!res) return undefined;
      await Promise.all([
        this.page.send('Input.dispatchMouseEvent', { x: res.x, y: res.y, type: 'mouseMoved' }),
        this.page.send('Input.dispatchMouseEvent', { x: res.x, y: res.y, type: 'mousePressed', button: 'left', clickCount: 1 }),
        this.page.send('Input.dispatchMouseEvent', { x: res.x, y: res.y, type: 'mouseReleased', button: 'left', clickCount: 1 }),
      ]);
      return true;
    }, timeout, 'enabled');
  }

  hover({ timeout } = {}) {
    return this.#use(async (id) => {
      const res = await this.#call(id, function () {
        if (!this.isConnected) return null;
        const rect = this.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return null;
        this.scrollIntoView({ block: 'nearest', inline: 'nearest' });
        const r = this.getBoundingClientRect();
        return { x: r.left + r.width / 2, y: r.top + r.height / 2 };
      });
      if (!res) return undefined;
      await this.page.send('Input.dispatchMouseEvent', { x: res.x, y: res.y, type: 'mouseMoved' });
      return true;
    }, timeout);
  }

  fill(value, { timeout } = {}) {
    return this.#use(async (id, state) => {
      const ok = await this.#call(id, function (st) {
        if (!this.isConnected) return false;
        const rect = this.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return false;
        if (st === 'enabled' && (this.matches(':disabled') || this.closest('[aria-disabled="true"]'))) return false;
        if (this.readOnly || !(this.isContentEditable || this.matches('textarea, input:not([type]), input:is([type=text], [type=search], [type=url], [type=tel], [type=email], [type=password], [type=number])'))) {
          throw new Error('Target is not an editable text field');
        }
        this.focus();
        if (this.isContentEditable) {
          const range = document.createRange();
          range.selectNodeContents(this);
          getSelection().removeAllRanges();
          getSelection().addRange(range);
        } else this.select();
        return true;
      }, state);
      if (!ok) return undefined;
      if (value) await this.page.send('Input.insertText', { text: value });
      else await this.page.press('Backspace');
      return true;
    }, timeout, 'enabled');
  }

  pressSequentially(text, { timeout } = {}) {
    return this.#use(async (id, state) => {
      const ok = await this.#call(id, function (st) {
        if (!this.isConnected) return false;
        const rect = this.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return false;
        if (st === 'enabled' && (this.matches(':disabled') || this.closest('[aria-disabled="true"]'))) return false;
        this.focus();
        return true;
      }, state);
      if (!ok) return undefined;
      const ops = [];
      for (const char of text) {
        const key = char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char;
        ops.push(this.page.press(key));
      }
      await Promise.all(ops);
      return true;
    }, timeout, 'enabled');
  }

  type(text, options) { return this.pressSequentially(text, options); }

  press(key, { timeout } = {}) {
    return this.#use(async (id, state) => {
      const ok = await this.#call(id, function (st) {
        if (!this.isConnected) return false;
        const rect = this.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return false;
        if (st === 'enabled' && (this.matches(':disabled') || this.closest('[aria-disabled="true"]'))) return false;
        this.focus();
        return true;
      }, state);
      if (!ok) return undefined;
      await this.page.press(key);
      return true;
    }, timeout, 'enabled');
  }

  selectOption(value, { timeout } = {}) {
    return this.#use(async (id, state) => {
      const res = await this.#call(id, function (st, v) {
        if (!this.isConnected) return null;
        const rect = this.getBoundingClientRect();
        if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return null;
        if (st === 'enabled' && (this.matches(':disabled') || this.closest('[aria-disabled="true"]'))) return null;
        if (this.localName !== 'select') throw new Error('Target is not a select element');
        const option = [...this.options].find(o => o.value === v && !o.disabled && !o.closest('optgroup')?.disabled);
        if (!option) throw new Error('No enabled option with value: ' + v);
        this.selectedIndex = option.index;
        this.dispatchEvent(new Event('input', { bubbles: true, composed: true }));
        this.dispatchEvent(new Event('change', { bubbles: true }));
        return [this.value];
      }, state, value);
      return res ?? undefined;
    }, timeout, 'enabled');
  }

  innerText({ timeout } = {}) {
    return this.#use(async (id) => {
      const res = await this.#call(id, function () {
        if (!this.isConnected) return null;
        return this.innerText ?? this.textContent;
      });
      return res === null ? undefined : res;
    }, timeout, 'attached');
  }

  waitFor({ timeout } = {}) {
    return this.#use(async (id) => {
      const ok = await this.#call(id, function () {
        if (!this.isConnected) return false;
        const rect = this.getBoundingClientRect();
        return Boolean(rect.width && rect.height && getComputedStyle(this).visibility === 'visible');
      });
      return ok ? true : undefined;
    }, timeout);
  }
  waitForElementState(_, options) { return this.waitFor(options); }
}
