import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { setTimeout as delay } from 'node:timers/promises';
import { isDeepStrictEqual } from 'node:util';
import { DirectPage } from './direct-session.js';
import { operationTimeout } from './launcher.js';
import { matchesAriaSnapshot, parseAriaSnapshot } from './runner-aria.js';

const assertionTimeout = 5_000;
const normalize = value => String(value ?? '').replace(/\s+/g, ' ').trim();

function matches(actual, expected, contains = false) {
  if (expected instanceof RegExp) return new RegExp(expected).test(actual);
  return contains ? normalize(actual).includes(normalize(expected)) : normalize(actual) === normalize(expected);
}

function matchesExact(actual, expected) {
  return expected instanceof RegExp ? new RegExp(expected).test(actual) : actual === expected;
}

async function within(promise, ms, signal) {
  const timer = new AbortController();
  const aborted = signal ? AbortSignal.any([signal, timer.signal]) : timer.signal;
  try {
    return await Promise.race([promise, delay(ms, undefined, { signal: aborted })]);
  } finally {
    timer.abort();
  }
}

// `strict` fails a probe that has not passed by the deadline, for probes that run user code.
async function poll(probe, timeout, message, signal, strict = false) {
  const ms = operationTimeout(timeout);
  const deadline = ms ? performance.now() + ms : Infinity;
  for (let interval = 8;; interval = Math.min(100, interval * 2)) {
    signal?.throwIfAborted();
    const attempt = probe(deadline - performance.now());
    const result = await (strict && ms ? within(attempt, Math.max(0, deadline - performance.now()), signal) : attempt);
    signal?.throwIfAborted();
    if (result !== undefined && (!strict || performance.now() < deadline)) return result;
    const remaining = deadline - performance.now();
    if (remaining <= 0) break;
    await delay(Math.min(interval, remaining), undefined, { signal });
    if (performance.now() >= deadline) break;
  }
  throw new Error(typeof message === 'function' ? message() : message);
}

async function inspect({ selectors, operation, value, remaining, previous }) {
  const normalize = text => String(text ?? '').replace(/\s+/g, ' ').trim();
  const match = (text, query) => {
    text = normalize(text);
    if (query.pattern !== undefined) return new RegExp(query.pattern, query.flags).test(text);
    return query.exact ? text === query.text : text.toLowerCase().includes(query.text.toLowerCase());
  };
  const textOf = el => el.matches('input[type=button],input[type=submit],input[type=reset]')
    ? el.value : el.textContent;
  const generated = (el, pseudo) => {
    const content = getComputedStyle(el, pseudo).content;
    return /^".*"$/.test(content) ? content.slice(1, -1) : '';
  };
  const labelText = el => generated(el, '::before') + textOf(el) + generated(el, '::after');
  const label = el => {
    const refs = el.getAttribute('aria-labelledby')?.trim().split(/\s+/)
      .map(id => el.ownerDocument.getElementById(id)).filter(Boolean);
    return normalize(refs?.length ? refs.map(labelText).join(' ') : '')
      || normalize(el.getAttribute('aria-label')) || [...(el.labels ?? [])].map(labelText).join(' ');
  };
  const accessibleName = el => {
    const labeled = normalize(label(el));
    if (labeled) return labeled;
    if (el.matches('textarea,input:not([type=button],[type=submit],[type=reset],[type=image],[type=hidden])')) {
      return normalize(el.title) || normalize(el.getAttribute('placeholder'));
    }
    return el.getAttribute('alt') || labelText(el) || el.title;
  };
  const roles = {
    A: 'link', AREA: 'link', BUTTON: 'button', LI: 'listitem', UL: 'list', OL: 'list', DL: 'list',
    DT: 'term', DD: 'definition', TEXTAREA: 'textbox', OPTION: 'option', OUTPUT: 'status',
    TABLE: 'table', TR: 'row', TD: 'cell', TH: 'columnheader', IMG: 'img', NAV: 'navigation',
    MAIN: 'main', ARTICLE: 'article', ASIDE: 'complementary', DIALOG: 'dialog',
    SUMMARY: 'button', PROGRESS: 'progressbar', METER: 'meter', HR: 'separator',
  };
  function role(el) {
    const explicit = el.getAttribute('role')?.trim().split(/\s+/)[0];
    if (explicit) return explicit;
    if (/^H[1-6]$/.test(el.tagName)) return 'heading';
    if (el.matches('a:not([href]),area:not([href])')) return;
    if (el.tagName === 'SELECT') return el.multiple || el.size > 1 ? 'listbox' : 'combobox';
    if (el.tagName === 'INPUT') {
      if (['button', 'submit', 'reset', 'image'].includes(el.type)) return 'button';
      if (['checkbox', 'radio'].includes(el.type)) return el.type;
      if (el.type === 'range') return 'slider';
      if (el.type === 'number') return 'spinbutton';
      if (['text', 'email', 'tel', 'url', 'search'].includes(el.type)) {
        return el.list ? 'combobox' : el.type === 'search' ? 'searchbox' : 'textbox';
      }
      return;
    }
    return roles[el.tagName];
  }
  function visible(el) {
    const style = getComputedStyle(el);
    const rect = el.getBoundingClientRect();
    return style.visibility === 'visible' && rect.width > 0 && rect.height > 0;
  }
  function ariaHidden(el) {
    if (el.closest('[aria-hidden="true"]')) return true;
    if (getComputedStyle(el).visibility !== 'visible') return true;
    for (let parent = el; parent; parent = parent.parentElement) {
      if (getComputedStyle(parent).display === 'none') return true;
    }
    return false;
  }
  const enabled = el => !el.matches(':disabled') && !el.closest('[aria-disabled="true"]');
  const checked = el => el.matches(':checked') || el.getAttribute('aria-checked') === 'true';
  let nodes = [document];
  for (const selector of selectors) {
    const { kind, query, index, name, includeHidden } = selector;
    if (kind === 'nth') {
      const node = nodes.at(index);
      nodes = node ? [node] : [];
    } else if (kind === 'filter') {
      nodes = nodes.filter(el => match(textOf(el), query));
    } else if (kind === 'css') {
      nodes = [...new Set(nodes.flatMap(el => [...el.querySelectorAll(query)]))];
    } else {
      nodes = [...new Set(nodes.flatMap(el => [...el.querySelectorAll('*')]))].filter(el => {
        if (kind === 'role') return role(el) === query && (includeHidden || !ariaHidden(el))
          && (!name || match(accessibleName(el), name));
        if (kind === 'label') return match(label(el), query) && (el.labels?.length
          || el.hasAttribute('aria-label') || el.hasAttribute('aria-labelledby'));
        if (kind === 'placeholder') return el.hasAttribute('placeholder') && match(el.getAttribute('placeholder'), query);
        if (kind === 'testId') return el.getAttribute('data-testid') === query;
        return !el.matches('script,style,head,head *') && match(textOf(el), query);
      });
      if (kind === 'text') {
        const ancestors = new Set();
        for (const el of nodes) for (let parent = el.parentElement; parent; parent = parent.parentElement) ancestors.add(parent);
        nodes = nodes.filter(el => !ancestors.has(el));
      }
    }
  }
  if (operation === 'count') return nodes.length;
  if (operation === 'texts') return nodes.map(textOf);
  if (operation === 'classes') return nodes.map(el => el.getAttribute('class') ?? '');
  if (operation === 'state') return { count: nodes.length, visible: nodes.length === 1 && visible(nodes[0]) };
  if (operation === 'element') return nodes.length === 1 ? nodes[0] : nodes.length;
  if (nodes.length !== 1) return { count: nodes.length };
  const [el] = nodes;
  if (operation === 'css') {
    const style = getComputedStyle(el);
    return { count: 1, css: style.getPropertyValue(value) || String(style[value] ?? '') };
  }
  if (operation === 'read') {
    const { x, y, width, height } = el.getBoundingClientRect();
    return { count: 1, visible: visible(el), enabled: enabled(el), checked: checked(el),
      focused: el.getRootNode().activeElement === el,
      box: el.getClientRects().length && getComputedStyle(el).visibility === 'visible' ? { x, y, width, height } : null,
      text: textOf(el), innerText: el.innerText ?? textOf(el),
      empty: el.matches('input,textarea') ? el.value === '' : !el.textContent?.trim(),
      value: el.matches('input,textarea,select') ? el.value : undefined,
      attribute: value === undefined ? undefined : el.getAttribute(value) };
  }
  const blocked = reason => ({ count: 1, reason });
  if (operation !== 'hover' && !enabled(el)) return blocked('element disabled');
  if (operation === 'focus') {
    el.focus?.();
    return el.contains(document.activeElement) ? { count: 1 } : blocked('element not focusable');
  }
  if (!visible(el)) return blocked('element not visible');
  if (operation === 'fill') {
    if (el.readOnly || !(el.isContentEditable || el.matches('textarea, input:not([type]), input:is([type=text],[type=search],[type=url],[type=tel],[type=email],[type=password],[type=number])'))) {
      throw new Error('Locator does not point to an editable text field');
    }
    el.focus();
    if (el.isContentEditable) {
      const range = document.createRange();
      range.selectNodeContents(el);
      getSelection().removeAllRanges();
      getSelection().addRange(range);
    } else el.select();
    return { count: 1 };
  }
  if (operation === 'check') {
    if (!el.matches('input:is([type=checkbox],[type=radio]),[role=checkbox],[role=radio],[role=switch]')) {
      throw new Error('Locator does not point to a checkbox or radio button');
    }
    if (checked(el) === value) return { count: 1 };
  }
  function box() {
    const { x, y, width, height } = el.getBoundingClientRect();
    return [x, y, width, height];
  }
  function clickPoint([x, y, width, height]) {
    let left = Math.max(0, x), right = Math.min(innerWidth, x + width);
    let top = Math.max(0, y), bottom = Math.min(innerHeight, y + height);
    if (left >= right || top >= bottom) return;
    const center = () => ({ x: (left + right) / 2, y: (top + bottom) / 2 });
    const viewportPoint = center();
    if (el.contains(document.elementFromPoint(viewportPoint.x, viewportPoint.y))) return viewportPoint;
    for (let parent = el.parentElement; parent && parent !== document.scrollingElement; parent = parent.parentElement) {
      const { overflowX, overflowY } = getComputedStyle(parent);
      if (overflowX === 'visible' && overflowY === 'visible') continue;
      const rect = parent.getBoundingClientRect();
      const clipX = rect.left + parent.clientLeft, clipY = rect.top + parent.clientTop;
      if (overflowX !== 'visible') {
        left = Math.max(left, clipX);
        right = Math.min(right, clipX + parent.clientWidth);
      }
      if (overflowY !== 'visible') {
        top = Math.max(top, clipY);
        bottom = Math.min(bottom, clipY + parent.clientHeight);
      }
    }
    if (left < right && top < bottom) return center();
  }
  function hitTest(point) {
    if (!point) return blocked('element outside the viewport');
    const { x, y } = point;
    const hit = document.elementFromPoint(x, y);
    if (el.contains(hit)) return { count: 1, point };
    const target = hit ? '<' + hit.localName + '>' : 'no element';
    return blocked('element covered by ' + target + ' at (' + x + ', ' + y + ')');
  }
  const sameBox = (a, b) => a.every((value, index) => value === b[index]);
  if (previous) {
    return sameBox(previous.box, box()) ? hitTest(previous.point) : blocked('element position not stable');
  }
  let scrolled = false;
  let initial = hitTest(clickPoint(box()));
  if (initial.reason) {
    el.scrollIntoView({ block: 'center', inline: 'center', behavior: 'instant' });
    scrolled = true;
    initial = hitTest(clickPoint(box()));
  }
  if (initial.reason) return initial;
  const rootHasAnim = root => {
    if (!root || typeof root.getAnimations !== 'function') return false;
    const anims = root.getAnimations();
    for (let i = 0; i < anims.length; i++) {
      if (anims[i].playState === 'running' || anims[i].pending) return true;
    }
    return false;
  };
  const hasAnim = node => {
    const seenDocs = new Set();
    let cur = node;
    while (cur && cur.nodeType === 1) {
      const rn = cur.getRootNode ? cur.getRootNode() : cur.ownerDocument;
      if (rn && !seenDocs.has(rn)) { seenDocs.add(rn); if (rootHasAnim(rn)) return true; }
      if (cur.ownerDocument && !seenDocs.has(cur.ownerDocument)) { seenDocs.add(cur.ownerDocument); if (rootHasAnim(cur.ownerDocument)) return true; }
      const next = cur.assignedSlot || cur.parentElement || (cur.getRootNode && cur.getRootNode().host) || null;
      if (next) { cur = next; continue; }
      const cw = cur.ownerDocument && cur.ownerDocument.defaultView;
      cur = (cw && cw !== window.top && cw.frameElement) ? cw.frameElement : null;
    }
    return false;
  };
  const animBefore = hasAnim(el);
  const stable = await new Promise(resolve => {
    const initialBox = (!scrolled && !animBefore) ? box() : undefined;
    const timer = remaining === undefined ? undefined : setTimeout(() => {
      cancelAnimationFrame(frame);
      resolve();
    }, Math.max(0, remaining));
    const compare = first => {
      const second = box();
      if (!sameBox(first, second)) {
        clearTimeout(timer);
        resolve(undefined);
        return;
      }
      if (initialBox && hasAnim(el)) {
        frame = requestAnimationFrame(() => {
          clearTimeout(timer);
          const third = box();
          resolve(sameBox(second, third) ? third : undefined);
        });
        return;
      }
      clearTimeout(timer);
      resolve(second);
    };
    let frame = requestAnimationFrame(() => {
      if (initialBox) compare(initialBox);
      else {
        const first = box();
        frame = requestAnimationFrame(() => compare(first));
      }
    });
  });
  if (!el.isConnected) return { count: 0 };
  if (!stable) return blocked('element position not stable');
  if (!visible(el)) return blocked('element not visible');
  if (operation !== 'hover' && !enabled(el)) return blocked('element disabled');
  return { ...hitTest(clickPoint(stable)), box: stable };
}

function textQuery(value, exact = false) {
  return value instanceof RegExp ? { pattern: value.source, flags: value.flags } : { text: normalize(value), exact };
}

const buttonBits = { left: 1, right: 2, middle: 4 };

class Mouse {
  #x = 0;
  #y = 0;
  #buttons = 0;

  constructor(page) {
    this.page = page;
  }

  #dispatch(type, params) {
    return this.page.send('Input.dispatchMouseEvent', { x: this.#x, y: this.#y, type, buttons: this.#buttons, ...params });
  }

  async move(x, y, { steps = 1 } = {}) {
    const fromX = this.#x, fromY = this.#y;
    const button = Object.keys(buttonBits).find(name => this.#buttons & buttonBits[name]) ?? 'none';
    for (let step = 1; step <= steps; step++) {
      this.#x = fromX + (x - fromX) * step / steps;
      this.#y = fromY + (y - fromY) * step / steps;
      await this.#dispatch('mouseMoved', { button });
    }
  }

  down({ button = 'left', clickCount = 1 } = {}) {
    this.#buttons |= buttonBits[button];
    return this.#dispatch('mousePressed', { button, clickCount });
  }

  up({ button = 'left', clickCount = 1 } = {}) {
    this.#buttons &= ~buttonBits[button];
    return this.#dispatch('mouseReleased', { button, clickCount });
  }

  async click(x, y, { button, clickCount = 1, delay: hold = 0 } = {}) {
    await this.move(x, y);
    for (let count = 1; count <= clickCount; count++) {
      await this.down({ button, clickCount: count });
      if (hold) await delay(hold, undefined, { signal: this.page.signal });
      await this.up({ button, clickCount: count });
    }
  }

  dblclick(x, y, options) { return this.click(x, y, { ...options, clickCount: 2 }); }
  wheel(deltaX, deltaY) { return this.#dispatch('mouseWheel', { deltaX, deltaY }); }
}

const scriptSource = (fn, arg) => typeof fn === 'function'
  ? '(' + fn.toString() + ')(' + (JSON.stringify(arg) ?? 'undefined') + ')' : fn;

function decode(result) {
  const special = result.unserializableValue;
  if (special?.endsWith('n')) return BigInt(special.slice(0, -1));
  return special === undefined ? result.value : Number(special);
}

function thrown(exceptionDetails) {
  return new Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
}

const inspectSource = '(' + inspect + ')';
const callInspector = 'function (args) { return (0, this)(args); }';

function mediaParams({ media, colorScheme, reducedMotion }) {
  return {
    media: media ?? '',
    features: [
      { name: 'prefers-color-scheme', value: colorScheme ?? '' },
      { name: 'prefers-reduced-motion', value: reducedMotion ?? '' },
    ],
  };
}

export class Page extends DirectPage {
  #inspector;

  constructor(client, targetId, options, getScope) {
    super(client, targetId);
    this.options = options;
    this.getScope = getScope;
    this.mouse = new Mouse(this);
    this.media = {};
    this.on('protocol', (method, params) => {
      if (method === 'Runtime.executionContextsCleared'
          || method === 'Page.frameNavigated' && !params.frame.parentId) {
        const inspector = this.#inspector;
        this.#inspector = undefined;
        if (inspector) void inspector.then(id => this.release(id), () => {});
      }
    });
    Object.assign(this.keyboard, {
      insertText: text => this.send('Input.insertText', { text }),
      type: async (text, { delay: pause = 0 } = {}) => {
        const chars = [...text];
        if (!pause) {
          await this.attach();
          for (let i = 0; i < chars.length; i += 32) {
            this.signal?.throwIfAborted();
            await Promise.all(chars.slice(i, i + 32).map(char => this.press(char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char)));
          }
          return;
        }
        for (const char of chars) {
          await this.press(char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char);
          await delay(pause, undefined, { signal: this.signal });
        }
      },
    });
  }

  get signal() { return this.getScope()?.signal; }

  async trackStep(label, action) {
    const pending = this.getScope()?.pendingSteps;
    const step = { label };
    pending?.add(step);
    try { return await action(step); }
    finally { pending?.delete(step); }
  }

  static async create(client, contextId, options, getScope) {
    const createParams = options.sharedBrowser
      ? { url: 'about:blank', browserContextId: contextId, newWindow: true, background: false }
      : { url: 'about:blank', browserContextId: contextId };
    const { targetId } = await client.send('Target.createTarget', createParams);
    const page = new Page(client, targetId, options, getScope);
    try {
      const viewport = options.viewport === undefined ? { width: 1280, height: 720 } : options.viewport;
      const commands = [['Runtime.enable', {}]];
      if (viewport) commands.push(['Emulation.setDeviceMetricsOverride', {
        ...viewport, deviceScaleFactor: 1, mobile: false,
      }]);
      const { colorScheme, reducedMotion } = options;
      if (colorScheme !== undefined || reducedMotion !== undefined) {
        if (colorScheme !== undefined) page.media.colorScheme = colorScheme;
        if (reducedMotion !== undefined) page.media.reducedMotion = reducedMotion;
        commands.push(['Emulation.setEmulatedMedia', mediaParams(page.media)]);
      }
      await page.attach(commands);
      return page;
    } catch (error) {
      page.dispose();
      throw error;
    }
  }

  send(method, params) {
    this.signal?.throwIfAborted();
    return super.send(method, params);
  }

  async evaluate(expression, arg) {
    if (typeof expression === 'function') expression = '0, ' + scriptSource(expression, arg);
    const { result, exceptionDetails } = await this.send('Runtime.evaluate', {
      expression, awaitPromise: true, returnByValue: true, userGesture: true,
    });
    if (exceptionDetails) throw thrown(exceptionDetails);
    return decode(result);
  }

  async #installInspector() {
    const { result, exceptionDetails } = await this.send('Runtime.evaluate', { expression: inspectSource });
    if (exceptionDetails) throw thrown(exceptionDetails);
    return result.objectId;
  }

  async inspect(args, { returnByValue = true, userGesture = true } = {}) {
    for (let attempt = 0; ; attempt++) {
      const inspector = this.#inspector ??= this.#installInspector();
      let response;
      try {
        response = await this.send('Runtime.callFunctionOn', {
          objectId: await inspector, functionDeclaration: callInspector,
          arguments: [{ value: args }], awaitPromise: true, returnByValue, userGesture,
        });
      } catch (error) {
        if (this.#inspector === inspector) this.#inspector = undefined;
        if (attempt || !/Could not find object with given id|Cannot find context with|Execution context was destroyed/.test(error.message)) {
          throw error;
        }
        continue;
      }
      if (response.exceptionDetails) throw thrown(response.exceptionDetails);
      return returnByValue ? decode(response.result) : response.result;
    }
  }

  async emulateMedia(options = {}) {
    Object.assign(this.media, Object.fromEntries(Object.entries(options).filter(([, value]) => value !== undefined)));
    await this.send('Emulation.setEmulatedMedia', mediaParams(this.media));
  }

  async setViewportSize({ width, height }) {
    await this.send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });
  }

  async addInitScript(script, arg) {
    if (typeof script === 'object') script = script.content ?? await readFile(script.path, 'utf8');
    await this.send('Page.addScriptToEvaluateOnNewDocument', { source: scriptSource(script, arg) });
  }

  waitForFunction(fn, arg, { timeout = this.options.timeout } = {}) {
    return this.trackStep('page.waitForFunction()', async () => (await poll(async () => {
      try {
        const value = await this.evaluate(fn, arg);
        return value ? { value } : undefined;
      } catch (error) {
        if (!/context was destroyed|Cannot find context|navigated or closed/i.test(error.message)) throw error;
      }
    }, timeout, 'Timed out waiting for function', this.signal, true)).value);
  }

  setContent(html, { timeout = this.options.timeout } = {}) {
    return this.trackStep('page.setContent()', async () => {
      await this.evaluate((html) => {
        document.open();
        document.write(html);
        document.close();
      }, html);
      await poll(async () => await this.evaluate('document.readyState') === 'complete' || undefined,
        timeout, 'Timed out waiting for page content to load', this.signal);
    });
  }

  goto(url, { timeout = this.options.timeout } = {}) {
    return this.trackStep('page.goto()', () =>
      super.goto(this.options.baseURL ? new URL(url, this.options.baseURL).href : url, { timeout }));
  }

  reload(options) { return this.trackStep('page.reload()', () => super.reload(options)); }

  content() {
    return this.evaluate(() => (document.doctype ? new XMLSerializer().serializeToString(document.doctype) : '')
      + document.documentElement.outerHTML);
  }

  locator(css) { return new Locator(this).locator(css); }
  getByRole(role, options) { return new Locator(this).getByRole(role, options); }
  getByLabel(text, options) { return new Locator(this).getByLabel(text, options); }
  getByText(text, options) { return new Locator(this).getByText(text, options); }
  getByPlaceholder(text, options) { return new Locator(this).getByPlaceholder(text, options); }
  getByTestId(id) { return new Locator(this).getByTestId(id); }
}

export class Locator {
  constructor(page, selectors = []) {
    this.page = page;
    this.selectors = selectors;
  }

  #add(kind, query, options) {
    return new Locator(this.page, [...this.selectors, { kind, query, ...options }]);
  }

  first() { return this.nth(0); }
  last() { return this.nth(-1); }
  nth(index) { return this.#add('nth', undefined, { index }); }
  filter({ hasText } = {}) { return hasText === undefined ? this : this.#add('filter', textQuery(hasText)); }
  locator(css) { return this.#add('css', css); }
  getByRole(role, { name, exact, includeHidden } = {}) {
    return this.#add('role', role, { name: name === undefined ? undefined : textQuery(name, exact), includeHidden });
  }
  getByLabel(text, { exact } = {}) { return this.#add('label', textQuery(text, exact)); }
  getByText(text, { exact } = {}) { return this.#add('text', textQuery(text, exact)); }
  getByPlaceholder(text, { exact } = {}) { return this.#add('placeholder', textQuery(text, exact)); }
  getByTestId(id) { return this.#add('testId', id); }

  inspect(operation, value, options) {
    return this.page.inspect({ selectors: this.selectors, operation, value, ...options });
  }

  #unique(state) {
    if (state.count > 1) throw new Error('Strict locator matched ' + state.count + ' elements');
    return state;
  }

  #step(method, action) {
    const [selector] = this.selectors;
    const target = this.selectors.length === 1 && selector.kind === 'css' ? selector.query : this.selectors;
    return this.page.trackStep('locator(' + JSON.stringify(target) + ').' + method + '()', action);
  }

  #retry(probe, timeout, step) {
    return poll(async remaining => {
      const state = this.#unique(await probe(remaining));
      step.reason = state.reason ?? (state.count === 0 ? 'element not found' : undefined);
      return step.reason === undefined ? state : undefined;
    }, timeout, () => 'Timed out waiting for ' + step.label + ': ' + step.reason, this.page.signal);
  }

  #find(operation, value, { timeout = this.page.options.timeout } = {}, step) {
    return this.#retry(() => this.inspect(operation, value), timeout, step);
  }

  async #click(operation, value, { timeout = this.page.options.timeout, delay: hold = 0, clickCount = 1, button = 'left' } = {}, step) {
    const deadline = hold && timeout ? performance.now() + timeout : Infinity;
    const { point } = await this.#retry(async remaining => {
      const state = await this.inspect(operation, value, { remaining: Number.isFinite(remaining) ? remaining : undefined });
      if (!state.point) return state;
      await this.page.mouse.move(state.point.x, state.point.y);
      const moved = await this.inspect(operation, value, { previous: state });
      // Hovering is complete once the pointer arrives, even if that removed the target.
      return operation === 'hover' && moved.count === 0 ? state : moved;
    }, timeout, step);
    if (!point || operation === 'hover') return;
    const { mouse } = this.page;
    if (operation === 'click' && hold === 0 && clickCount === 1) {
      await Promise.all([mouse.down({ button }), mouse.up({ button })]);
    } else {
      const timedOut = () => new Error('Timed out waiting for ' + step.label);
      for (let count = 1; count <= clickCount; count++) {
        if (performance.now() >= deadline) throw timedOut();
        await mouse.down({ button, clickCount: count });
        try {
          const remaining = deadline - performance.now();
          if (hold && remaining > 0) {
            await delay(Math.min(hold, remaining), undefined, { signal: this.page.signal });
          }
          if (remaining <= 0 || hold >= remaining || performance.now() >= deadline) throw timedOut();
        } finally {
          await mouse.up({ button, clickCount: count });
        }
      }
    }
  }

  click(options) { return this.#step('click', step => this.#click('click', undefined, options, step)); }
  dblclick(options) { return this.#step('dblclick', step => this.#click('click', undefined, { ...options, clickCount: 2 }, step)); }
  async dispatchEvent(type, eventInit, options) {
    await this.evaluate((el, { type, eventInit }) => {
      const win = el.ownerDocument.defaultView;
      const constructors = {
        mouse: /^(click|dblclick|auxclick|contextmenu|mouse\w+)$/,
        focus: /^(blur|focus|focusin|focusout)$/,
        keyboard: /^key(down|press|up)$/,
        pointer: /^(pointer\w+|gotpointercapture|lostpointercapture)$/,
        drag: /^(drag\w*|drop)$/,
        touch: /^touch(start|move|end|cancel)$/,
        wheel: /^wheel$/,
        input: /^(beforeinput|input)$/,
      };
      const key = Object.keys(constructors).find(key => constructors[key].test(type));
      const constructor = key && win[key[0].toUpperCase() + key.slice(1) + 'Event'];
      const init = { bubbles: true, cancelable: true, composed: true, ...eventInit };
      const event = constructor ? new constructor(type, init) : new win.CustomEvent(type, init);
      el.dispatchEvent(event);
    }, { type, eventInit }, options);
  }

  async ariaNodes() {
    const result = await this.page.inspect({ selectors: this.selectors, operation: 'element' }, {
      returnByValue: false, userGesture: false,
    });
    if (!result.objectId) {
      this.#unique({ count: result.value });
      return;
    }
    try {
      const { node } = await this.page.send('DOM.describeNode', { objectId: result.objectId });
      const { nodes } = await this.page.send('Accessibility.queryAXTree', { backendNodeId: node.backendNodeId });
      const hrefs = new Map();
      await Promise.all(nodes.map(async ({ ignored, role, backendDOMNodeId }) => {
        if (ignored || role?.value !== 'link' || backendDOMNodeId === undefined) return;
        const link = backendDOMNodeId === node.backendNodeId ? node
          : (await this.page.send('DOM.describeNode', { backendNodeId: backendDOMNodeId })).node;
        const attributes = link.attributes ?? [];
        for (let i = 0; i < attributes.length; i += 2) {
          if (attributes[i] === 'href') hrefs.set(backendDOMNodeId, attributes[i + 1]);
        }
      }));
      return { nodes, root: node.backendNodeId, hrefs };
    } finally {
      await this.page.release(result.objectId);
    }
  }
  hover(options) { return this.#step('hover', step => this.#click('hover', undefined, options, step)); }
  focus(options) {
    return this.#step('focus', async step => { await this.#find('focus', undefined, options, step); });
  }
  boundingBox(options) { return this.#read('boundingBox', 'box', undefined, options); }

  evaluate(fn, arg, { timeout = this.page.options.timeout } = {}) {
    return this.#step('evaluate', async step => {
      const element = await poll(async () => {
        const result = await this.page.inspect({ selectors: this.selectors, operation: 'element' }, {
          returnByValue: false, userGesture: false,
        });
        if (result.objectId) return result;
        this.#unique({ count: result.value });
        step.reason = 'element not found';
      }, timeout, () => 'Timed out waiting for ' + step.label + ': ' + step.reason, this.page.signal);
      try {
        const { result, exceptionDetails } = await this.page.send('Runtime.callFunctionOn', {
          objectId: element.objectId,
          functionDeclaration: 'function (arg) { return (' + fn.toString() + ')(this, arg); }',
          arguments: [{ value: arg }], awaitPromise: true, returnByValue: true, userGesture: true,
        });
        if (exceptionDetails) throw thrown(exceptionDetails);
        return decode(result);
      } finally {
        await this.page.release(element.objectId);
      }
    });
  }
  fill(value, options) {
    return this.#step('fill', async step => {
      await this.#find('fill', undefined, options, step);
      if (value) await this.page.send('Input.insertText', { text: value });
      else await this.page.press('Backspace');
    });
  }

  type(text, options) {
    return this.#step('type', async step => {
      await this.#find('focus', undefined, options, step);
      await this.page.attach();
      const chars = [...text];
      for (let i = 0; i < chars.length; i += 32) {
        this.page.signal?.throwIfAborted();
        await Promise.all(chars.slice(i, i + 32).map(char => this.page.press(char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char)));
      }
    });
  }

  press(key, options) {
    return this.#step('press', async step => {
      await this.#find('focus', undefined, options, step);
      await this.page.press(key);
    });
  }

  #check(checked, options) {
    return this.#step(checked ? 'check' : 'uncheck', async step => {
      await this.#click('check', checked, options, step);
      if ((await this.#find('read', undefined, options, step)).checked !== checked) {
        throw new Error('Click did not change the checked state');
      }
    });
  }
  check(options) { return this.#check(true, options); }
  uncheck(options) { return this.#check(false, options); }
  #read(method, key, attribute, options) {
    return this.#step(method, async step => (await this.#find('read', attribute, options, step))[key]);
  }
  textContent(options) { return this.#read('textContent', 'text', undefined, options); }
  innerText(options) { return this.#read('innerText', 'innerText', undefined, options); }
  async inputValue(options) {
    const value = await this.#read('inputValue', 'value', undefined, options);
    if (value === undefined) throw new Error('Locator does not point to an input, textarea, or select');
    return value;
  }
  getAttribute(name, options) { return this.#read('getAttribute', 'attribute', name, options); }
  count() { return this.inspect('count'); }
  allTextContents() { return this.inspect('texts'); }
  async isVisible() { return this.#unique(await this.inspect('state')).visible; }
  async waitFor({ state = 'visible', timeout = this.page.options.timeout } = {}) {
    const predicates = {
      attached: result => result.count === 1, detached: result => result.count === 0,
      visible: result => result.visible, hidden: result => !result.visible,
    };
    if (!Object.hasOwn(predicates, state)) throw new Error('Unknown locator state: ' + state);
    await this.#step('waitFor', () => poll(
      async () => predicates[state](this.#unique(await this.inspect('state'))) || undefined,
      timeout, 'Timed out waiting for locator to be ' + state, this.page.signal,
    ));
  }
}

const sync = {
  toBe: Object.is,
  toEqual: (actual, expected) => {
    try { assert.deepStrictEqual(actual, expected); return true; }
    catch (error) { if (error.code !== 'ERR_ASSERTION') throw error; return false; }
  },
  toContain: (actual, expected) => actual.includes(expected),
  toBeTruthy: Boolean,
  toBeFalsy: actual => !actual,
  toMatch: (actual, expected) => expected instanceof RegExp ? new RegExp(expected).test(actual) : actual.includes(expected),
  toHaveLength: (actual, expected) => actual.length === expected,
  toBeNull: actual => actual === null,
  toBeGreaterThan: (actual, expected) => numeric(actual) > numeric(expected),
  toBeLessThan: (actual, expected) => numeric(actual) < numeric(expected),
  toMatchObject: (actual, expected) => {
    if (!actual || typeof actual !== 'object' || !expected || typeof expected !== 'object') {
      throw new TypeError('toMatchObject expects objects');
    }
    return matchesObject(actual, expected);
  },
};

function numeric(value) {
  if (typeof value !== 'number' && typeof value !== 'bigint') throw new TypeError('Expected a number: ' + format(value));
  return value;
}

function matchesObject(actual, expected) {
  if (Array.isArray(expected)) {
    return Array.isArray(actual) && actual.length === expected.length
      && expected.every((item, index) => matchesObject(actual[index], item));
  }
  if (Object.prototype.toString.call(expected) !== '[object Object]') return isDeepStrictEqual(actual, expected);
  return Boolean(actual) && typeof actual === 'object' && Reflect.ownKeys(expected)
    .filter(key => Object.prototype.propertyIsEnumerable.call(expected, key))
    .every(key => key in actual && matchesObject(actual[key], expected[key]));
}
const format = (value) => JSON.stringify(value, (_, item) => typeof item === 'bigint' ? item + 'n' : item) ?? String(value);

export function expect(actual, negated = false) {
  const locator = actual instanceof Locator;
  const page = actual instanceof Page ? actual : locator ? actual.page : undefined;
  const message = (name, expected) => 'Expected ' + (locator ? 'locator' : page ? 'page' : format(actual))
    + ' ' + (negated ? 'not ' : '') + name + (expected === undefined ? '' : ' ' + format(expected));
  function retry(name, expected, timeout, probe) {
    return page.trackStep('expect(' + (locator ? 'locator' : 'page') + ').' + name + '()', () => poll(async () => {
      const pass = await probe();
      return pass !== undefined && Boolean(pass) !== negated || undefined;
    }, timeout ?? assertionTimeout, message(name, expected), page.signal));
  }
  const web = (name, probe) => (expected, { timeout } = {}) => retry(name, expected, timeout, () => probe(expected));
  const state = (name, probe) => ({ timeout } = {}) => retry(name, undefined, timeout, probe);
  async function read(probe, attribute, operation = 'read') {
    const result = await actual.inspect(operation, attribute);
    if (result.count > 1) throw new Error('Strict locator matched ' + result.count + ' elements');
    return result.count ? probe(result) : undefined;
  }
  return {
    get not() { return expect(actual, !negated); },
    ...Object.fromEntries(Object.entries(sync).map(([name, probe]) => [name, (expected) => {
      if (Boolean(probe(actual, expected)) === negated) throw new Error(message(name, expected));
    }])),
    ...(locator ? {
      toBeVisible: state('toBeVisible', () => actual.isVisible()),
      toBeHidden: state('toBeHidden', async () => !(await actual.isVisible())),
      toBeEmpty: state('toBeEmpty', () => read(result => result.empty)),
      toHaveClass: web('toHaveClass', async expected => {
        const classes = await actual.inspect('classes');
        if (Array.isArray(expected)) {
          return classes.length === expected.length && expected.every((value, i) => matchesExact(classes[i], value));
        }
        if (classes.length > 1) throw new Error('Strict locator matched ' + classes.length + ' elements');
        return classes.length ? matchesExact(classes[0], expected) : undefined;
      }),
      toMatchAriaSnapshot: (expected, { timeout } = {}) => {
        const template = parseAriaSnapshot(expected);
        return retry('toMatchAriaSnapshot', expected, timeout, async () => {
          const tree = await actual.ariaNodes();
          return tree && matchesAriaSnapshot(tree, template);
        });
      },
      toHaveText: web('toHaveText', async expected => Array.isArray(expected)
        ? compareTexts(await actual.allTextContents(), expected, false)
        : read(result => matches(result.text, expected))),
      toContainText: web('toContainText', async expected => Array.isArray(expected)
        ? compareTexts(await actual.allTextContents(), expected, true)
        : read(result => matches(result.text, expected, true))),
      toHaveValue: web('toHaveValue', expected => read(result => result.value === undefined ? undefined : matchesExact(result.value, expected))),
      toHaveCount: web('toHaveCount', async expected => await actual.count() === expected),
      toHaveAttribute: (name, expected, { timeout } = {}) => retry('toHaveAttribute', name, timeout,
        () => read(({ attribute }) => attribute !== null && (expected === undefined || matchesExact(attribute, expected)), name)),
      toBeChecked: state('toBeChecked', () => read(result => result.checked)),
      toBeDisabled: state('toBeDisabled', () => read(result => !result.enabled)),
      toBeEnabled: state('toBeEnabled', () => read(result => result.enabled)),
      toBeFocused: state('toBeFocused', () => read(result => result.focused)),
      toHaveCSS: (name, expected, { timeout } = {}) => retry('toHaveCSS', expected, timeout,
        () => read(({ css }) => matchesExact(css, expected), name, 'css')),
    } : page ? {
      toHaveTitle: web('toHaveTitle', async expected => matches(await actual.title(), expected)),
      toHaveURL: web('toHaveURL', expected => matches(actual.url(),
        typeof expected === 'string' && page.options.baseURL ? new URL(expected, page.options.baseURL).href : expected)),
    } : {}),
  };
}

function pollValue(probe, options, negated) {
  const { timeout = assertionTimeout, message } = options;
  return {
    get not() { return pollValue(probe, options, !negated); },
    ...Object.fromEntries(Object.entries(sync).map(([name, matcher]) => [name, async (expected) => {
      let actual;
      await poll(async () => {
        actual = await probe();
        try { return Boolean(matcher(actual, expected)) !== negated || undefined; }
        catch { return undefined; }
      }, timeout, () => (message ? message + ': ' : '') + 'Expected polled ' + format(actual) + ' '
        + (negated ? 'not ' : '') + name + (expected === undefined ? '' : ' ' + format(expected)), undefined, true);
    }])),
  };
}

expect.poll = (probe, options = {}) => pollValue(probe, options, false);

function compareTexts(actual, expected, contains) {
  if (!contains) return actual.length === expected.length && expected.every((text, index) => matches(actual[index], text));
  let index = 0;
  for (const text of actual) if (index < expected.length && matches(text, expected[index], true)) index++;
  return index === expected.length;
}
