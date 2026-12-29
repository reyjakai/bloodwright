import { EventEmitter } from 'node:events';
import { writeFile } from 'node:fs/promises';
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
    const { targetId } = await this.client.send('Target.createTarget', {
      url: 'about:blank', browserContextId: this.id,
    });
    return this.add(targetId);
  }

  newCDPSession(page) {
    return page;
  }
}

export async function launchDirectSession(options) {
  const client = await launchDirect(options);
  const browser = new EventEmitter();
  let context;
  client.once('disconnect', () => {
    for (const page of context?.pages() ?? []) page.dispose();
    browser.emit('disconnected');
  });
  client.on('event', ({ method, params }) => {
    if (method === 'Target.targetCreated' && context && params.targetInfo.browserContextId === context.id
        && params.targetInfo.type === 'page') context.add(params.targetInfo.targetId);
    if (method === 'Target.targetDestroyed') context?.remove(params.targetId);
  });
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

  constructor(client, targetId) {
    super();
    this.client = client;
    this.targetId = targetId;
    this.keyboard = { press: key => this.press(key) };
  }

  async #attach() {
    const { sessionId } = await this.client.send('Target.attachToTarget', { targetId: this.targetId, flatten: true });
    if (this.isClosed()) throw new Error('Tab is closed');
    const onEvent = message => {
      if (message.sessionId !== sessionId) return;
      const { method, params } = message;
      if (method === 'Page.javascriptDialogOpening' && params.hasBrowserHandler !== false) {
        void this.client.send('Page.handleJavaScriptDialog', { accept: false }, sessionId).catch(() => {});
      }
      if (method === 'Page.frameNavigated' && !params.frame.parentId) {
        this.#frameId = params.frame.id;
        this.#url = params.frame.url + (params.frame.urlFragment ?? '');
        this.emit('framenavigated', this.#frame);
      }
      if (method === 'Page.navigatedWithinDocument' && params.frameId === this.#frameId) {
        this.#url = params.url;
        this.emit('framenavigated', this.#frame);
      }
      this.emit('protocol', method, params);
    };
    this.client.on('event', onEvent);
    this.#lifetime.signal.addEventListener('abort', () => this.client.off('event', onEvent), { once: true });
    // Pipeline all 3 initial Page setup commands in a single burst (CDP preserves FIFO order per session).
    const [, , { frameTree: { frame } }] = await Promise.all([
      this.client.send('Page.enable', {}, sessionId),
      this.client.send('Page.setLifecycleEventsEnabled', { enabled: true }, sessionId),
      this.client.send('Page.getFrameTree', {}, sessionId),
    ]);
    this.#frameId = frame.id;
    this.#url = frame.url + (frame.urlFragment ?? '');
    return sessionId;
  }

  async attach() {
    if (this.isClosed()) throw new Error('Tab is closed');
    return this.#session ??= this.#attach();
  }

  async send(method, params) {
    return this.client.send(method, params, await this.attach());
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
    // Fast single-round-trip path via returnByValue: true; falls back only for circular/BigInt objects.
    try {
      const response = await this.send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
      return evaluated(response);
    } catch (error) {
      if (!/circular|Object reference chain|BigInt|couldn't be returned by value/i.test(error?.message ?? '')) throw error;
    }
    const response = await this.send('Runtime.evaluate', { expression, awaitPromise: true });
    const value = evaluated(response);
    const objectId = response.result.objectId;
    if (!objectId) return value;
    try {
      const json = evaluated(await this.send('Runtime.callFunctionOn', {
        objectId, returnByValue: true,
        functionDeclaration: function () {
          const ancestors = [];
          return JSON.stringify(this, function (_, item) {
            if (typeof item === 'bigint') return item.toString();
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
    if (path !== undefined) await writeFile(path, png);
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
    const value = key === 'Space' ? ' ' : mask & 8 && /^[a-z]$/.test(key) ? key.toUpperCase() : key;
    const char = [...value].length === 1;
    const namedVirtualKey = Object.hasOwn(codes, value) ? codes[value]
      : /^F(?:[1-9]|1[0-2])$/.test(value) ? 111 + Number(value.slice(1)) : 0;
    const charVirtualKey = Object.hasOwn(punctuation, value) ? punctuation[value]
      : /^[a-zA-Z0-9]$/.test(value) ? value.toUpperCase().charCodeAt(0) : 0;
    if (!namedVirtualKey && !char) throw new Error('Unknown key: ' + key);
    const virtualKey = namedVirtualKey || charVirtualKey;
    const keyCode = Object.hasOwn(keyCodes, value) ? keyCodes[value]
      : /^F(?:[1-9]|1[0-2])$/.test(value) ? value
      : /^[a-zA-Z]$/.test(value) ? 'Key' + value.toUpperCase()
      : /^[0-9]$/.test(value) ? 'Digit' + value : punctuationCodes[value];
    const text = !(mask & 7) ? char ? value : value === 'Enter' ? '\r' : undefined : undefined;
    const params = { key: value, modifiers: mask, windowsVirtualKeyCode: virtualKey };
    if (keyCode) params.code = keyCode;
    // Pipeline keyDown + keyUp in one burst (CDP preserves FIFO ordering per session).
    await Promise.all([
      this.send('Input.dispatchKeyEvent', { ...params, type: text ? 'keyDown' : 'rawKeyDown', text }),
      this.send('Input.dispatchKeyEvent', { ...params, type: 'keyUp' }),
    ]);
  }
}

// Playwright-compatible in-page selector resolver for DirectSelector (supports CSS,
// text=, role=role[name="..."], :has-text(...), xpath=, css=, and >> chaining).
const pwQueryHelper = `function __bwQuery(root, raw) {
  const parts = raw.split(/\\s*>>\\s*/);
  let scopes = [root];
  for (let step of parts) {
    step = step.trim();
    const next = [];
    const seen = new Set();
    const push = el => { if (el && !seen.has(el)) { seen.add(el); next.push(el); } };
    for (const sc of scopes) {
      if (step.startsWith('xpath=')) {
        const xp = step.slice(6);
        const it = document.evaluate(xp, sc, null, XPathResult.ORDERED_NODE_SNAPSHOT_TYPE, null);
        for (let i = 0; i < it.snapshotLength; i++) push(it.snapshotItem(i));
      } else if (step.startsWith('text=')) {
        let q = step.slice(5).trim();
        const exact = (q.startsWith('"') && q.endsWith('"')) || (q.startsWith("'") && q.endsWith("'"));
        if (exact) q = q.slice(1, -1);
        const ql = q.toLowerCase();
        const all = sc.querySelectorAll('*');
        for (const el of all) {
          if (el.tagName === 'SCRIPT' || el.tagName === 'STYLE') continue;
          const t = (el.innerText ?? el.textContent ?? '').trim();
          const hit = exact ? t === q : t.toLowerCase().includes(ql);
          if (hit) {
            let childHit = false;
            for (const c of el.children) {
              const ct = (c.innerText ?? c.textContent ?? '').trim();
              if (exact ? ct === q : ct.toLowerCase().includes(ql)) { childHit = true; break; }
            }
            if (!childHit) push(el);
          }
        }
      } else if (step.startsWith('role=')) {
        const m = /^role=([a-z]+)(?:\\[name=(?:"([^"]*)"|'([^']*)')\\])?/i.exec(step);
        if (m) {
          const wantRole = m[1].toLowerCase();
          const wantName = m[2] ?? m[3];
          const roleMap = {
            button: 'button, [role="button"], input[type="button"], input[type="submit"]',
            link: 'a[href], [role="link"]',
            textbox: 'input:not([type]), input[type="text"], input[type="search"], input[type="email"], input[type="url"], input[type="tel"], input[type="password"], textarea, [role="textbox"]',
            checkbox: 'input[type="checkbox"], [role="checkbox"]',
            combobox: 'select, [role="combobox"]',
            heading: 'h1, h2, h3, h4, h5, h6, [role="heading"]',
            tab: '[role="tab"]',
          };
          const cand = sc.querySelectorAll(roleMap[wantRole] || ('[role="' + wantRole + '"]'));
          for (const el of cand) {
            if (wantName === undefined) { push(el); continue; }
            const lbl = el.getAttribute('aria-label')
              || (el.id && document.querySelector('label[for="' + CSS.escape(el.id) + '"]')?.textContent)
              || el.closest('label')?.textContent
              || el.textContent || el.value || '';
            if (lbl.trim().includes(wantName)) push(el);
          }
        }
      } else if (step.includes(':has-text(')) {
        const hm = /^(.*?):has-text\\((?:"([^"]*)"|'([^']*)')\\)$/.exec(step);
        if (hm) {
          const base = hm[1].trim() || '*';
          const needle = (hm[2] ?? hm[3] ?? '').toLowerCase();
          for (const el of sc.querySelectorAll(base)) {
            if ((el.innerText ?? el.textContent ?? '').toLowerCase().includes(needle)) push(el);
          }
        }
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
    this.isPlainCss = !/(?:^|>>\s*)(?:text=|role=|xpath=|css=)|:has-text\(|>>/.test(selector);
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
      el.scrollIntoView({ block: 'nearest', inline: 'nearest' });
      const r = el.getBoundingClientRect();
      if (!r.width || !r.height) throw new Error('Target has no visible content');
      const x = r.left + r.width / 2, y = r.top + r.height / 2;
      const hit = el.ownerDocument.elementFromPoint(x, y);
      if (hit !== el && !el.contains(hit)) throw new Error('Cannot click target: another element obscures it');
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
      el.scrollIntoView({ block: 'nearest', inline: 'nearest' });
      const r = el.getBoundingClientRect();
      if (!r.width || !r.height) throw new Error('Target has no visible content');
      return { ready: true, x: r.left + r.width / 2, y: r.top + r.height / 2 };
    `, timeout);
    await this.page.send('Input.dispatchMouseEvent', { x, y, type: 'mouseMoved' });
  }

  async fill(value, { timeout } = {}) {
    await this.#evalCheck('enabled', `
      if (el.readOnly || !(el.isContentEditable || el.matches('textarea, input:not([type]), input:is([type=text], [type=search], [type=url], [type=tel], [type=email], [type=password], [type=number])'))) {
        throw new Error('Target is not an editable text field');
      }
      el.focus();
      if (el.isContentEditable) {
        const range = document.createRange();
        range.selectNodeContents(el);
        getSelection().removeAllRanges();
        getSelection().addRange(range);
      } else el.select();
      return { ready: true };
    `, timeout);
    if (value) await this.page.send('Input.insertText', { text: value });
    else await this.page.press('Backspace');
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
