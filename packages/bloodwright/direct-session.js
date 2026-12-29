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
    await this.client.send('Page.enable', {}, sessionId);
    await this.client.send('Page.setLifecycleEventsEnabled', { enabled: true }, sessionId);
    const { frameTree: { frame } } = await this.client.send('Page.getFrameTree', {}, sessionId);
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
      await this.release(objectId);
    }
  }

  title() { return this.evaluate('document.title'); }

  async #navigate(action, timeout) {
    const milliseconds = operationTimeout(timeout);
    await this.attach();
    const signal = milliseconds
      ? AbortSignal.any([this.#lifetime.signal, AbortSignal.timeout(milliseconds)])
      : this.#lifetime.signal;
    let matches = () => false;
    const events = [];
    const { promise, resolve, reject } = Promise.withResolvers();
    void promise.catch(() => {});
    const onProtocol = (method, params) => {
      if ((params?.frameId ?? params?.frame?.id) !== this.#frameId) return;
      if (method !== 'Page.navigatedWithinDocument'
          && !(method === 'Page.lifecycleEvent' && params.name === 'load')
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
          ? method === 'Page.lifecycleEvent' && params.loaderId === navigation.loaderId
          : method === 'Page.navigatedWithinDocument';
      if (!events.some(args => matches(...args))) await promise;
    } finally {
      signal.removeEventListener('abort', onAbort);
      this.off('protocol', onProtocol);
    }
  }

  goto(url, { timeout } = {}) {
    return this.#navigate(() => this.send('Page.navigate', { url }), timeout);
  }

  reload({ timeout } = {}) {
    return this.#navigate(async () => { await this.send('Page.reload'); }, timeout);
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
    const resolveObject = async () => {
      const response = await this.send('Runtime.evaluate', {
        expression: `(() => {
          const matches = document.querySelectorAll(${JSON.stringify(selector)});
          if (matches.length > 1) throw new Error('CSS selector matched multiple elements');
          return matches[0];
        })()`,
      });
      evaluated(response);
      return response.result.objectId;
    };
    return new DirectElement(this, resolveObject, true);
  }

  async withRef(backendNodeId, operation) {
    const { object: { objectId } } = await this.send('DOM.resolveNode', { backendNodeId });
    try {
      return await operation(new DirectElement(this, () => objectId), true);
    } finally {
      await this.release(objectId);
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
    await this.send('Input.dispatchKeyEvent', { ...params, type: text ? 'keyDown' : 'rawKeyDown', text });
    await this.send('Input.dispatchKeyEvent', { ...params, type: 'keyUp' });
  }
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
    while (true) {
      const id = await this.resolveObject();
      if (id) {
        try {
          if (await this.#call(id, function (state) {
            if (!this.isConnected) return false;
            if (state === 'attached') return true;
            const rect = this.getBoundingClientRect();
            if (!rect.width || !rect.height || getComputedStyle(this).visibility !== 'visible') return false;
            return state !== 'enabled' || !(this.matches(':disabled') || this.closest('[aria-disabled="true"]'));
          }, state)) return await action(id);
        } finally {
          if (this.release) await this.page.release(id);
        }
      }
      if (performance.now() >= until) throw new Error('Timed out waiting for target to be ' + state);
      await delay(Math.min(50, until - performance.now()));
    }
  }

  async #point(id) {
    await this.page.send('DOM.scrollIntoViewIfNeeded', { objectId: id });
    const { quads } = await this.page.send('DOM.getContentQuads', { objectId: id });
    if (!quads?.length) throw new Error('Target has no visible content');
    const [x1, y1, x2, y2, x3, y3, x4, y4] = quads[0];
    return { x: (x1 + x2 + x3 + x4) / 4, y: (y1 + y2 + y3 + y4) / 4 };
  }

  click({ timeout } = {}) {
    return this.#use(async id => {
      const point = await this.#point(id);
      await this.page.send('Input.dispatchMouseEvent', { ...point, type: 'mouseMoved' });
      const receivesClick = await this.#call(id, function (x, y) {
        const hit = this.ownerDocument.elementFromPoint(x, y);
        return hit === this || this.contains(hit);
      }, point.x, point.y);
      if (!receivesClick) throw new Error('Cannot click target: another element obscures it');
      for (const type of ['mousePressed', 'mouseReleased']) {
        await this.page.send('Input.dispatchMouseEvent', { ...point, type, button: 'left', clickCount: 1 });
      }
    }, timeout, 'enabled');
  }

  hover({ timeout } = {}) {
    return this.#use(async id => {
      await this.page.send('Input.dispatchMouseEvent', { ...await this.#point(id), type: 'mouseMoved' });
    }, timeout);
  }

  fill(value, { timeout } = {}) {
    return this.#use(async id => {
      await this.#call(id, function () {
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
      });
      if (value) await this.page.send('Input.insertText', { text: value });
      else await this.page.press('Backspace');
    }, timeout, 'enabled');
  }

  pressSequentially(text, { timeout } = {}) {
    return this.#use(async id => {
      await this.page.send('DOM.focus', { objectId: id });
      for (const char of text) {
        const key = char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char;
        await this.page.press(key);
      }
    }, timeout, 'enabled');
  }

  type(text, options) { return this.pressSequentially(text, options); }

  press(key, { timeout } = {}) {
    return this.#use(async id => {
      await this.page.send('DOM.focus', { objectId: id });
      await this.page.press(key);
    }, timeout, 'enabled');
  }

  selectOption(value, { timeout } = {}) {
    return this.#use(id => this.#call(id, function (value) {
      if (this.localName !== 'select') throw new Error('Target is not a select element');
      const option = [...this.options].find(option =>
        option.value === value && !option.disabled && !option.closest('optgroup')?.disabled);
      if (!option) throw new Error('No enabled option with value: ' + value);
      this.selectedIndex = option.index;
      this.dispatchEvent(new Event('input', { bubbles: true, composed: true }));
      this.dispatchEvent(new Event('change', { bubbles: true }));
      return [this.value];
    }, value), timeout, 'enabled');
  }

  innerText({ timeout } = {}) {
    return this.#use(id => this.#call(id, function () { return this.innerText ?? this.textContent; }), timeout, 'attached');
  }

  waitFor({ timeout } = {}) { return this.#use(() => {}, timeout); }
  waitForElementState(_, options) { return this.waitFor(options); }
}
