import assert from 'node:assert/strict';
import { setTimeout as delay } from 'node:timers/promises';
import { DirectPage } from './direct-session.js';
import { operationTimeout } from './launcher.js';

const assertionTimeout = 5_000;
const normalize = value => String(value ?? '').replace(/\s+/g, ' ').trim();

function matches(actual, expected, contains = false) {
  if (expected instanceof RegExp) return new RegExp(expected).test(actual);
  return contains ? normalize(actual).includes(normalize(expected)) : normalize(actual) === normalize(expected);
}

function matchesExact(actual, expected) {
  return expected instanceof RegExp ? new RegExp(expected).test(actual) : actual === expected;
}

async function poll(probe, timeout, message, signal) {
  const ms = operationTimeout(timeout);
  const deadline = ms ? performance.now() + ms : Infinity;
  for (let interval = 8;; interval = Math.min(100, interval * 2)) {
    signal?.throwIfAborted();
    const result = await probe(deadline - performance.now());
    signal?.throwIfAborted();
    if (result !== undefined) return result;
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
  const label = el => {
    const refs = el.getAttribute('aria-labelledby')?.trim().split(/\s+/)
      .map(id => el.ownerDocument.getElementById(id)).filter(Boolean);
    return refs?.length ? refs.map(textOf).join(' ')
      : el.getAttribute('aria-label') ?? [...(el.labels ?? [])].map(textOf).join(' ');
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
          && (!name || match(label(el) || el.getAttribute('alt') || textOf(el) || el.title, name));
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
  if (operation === 'state') return { count: nodes.length, visible: nodes.length === 1 && visible(nodes[0]) };
  if (nodes.length !== 1) return { count: nodes.length };
  const [el] = nodes;
  if (operation === 'read') {
    return { count: 1, visible: visible(el), enabled: enabled(el), checked: checked(el),
      text: textOf(el), innerText: el.innerText ?? textOf(el),
      value: el.matches('input,textarea,select') ? el.value : undefined,
      attribute: value === undefined ? undefined : el.getAttribute(value) };
  }
  const blocked = reason => ({ count: 1, reason });
  if (!enabled(el)) return blocked('element disabled');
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
  let initial = hitTest(clickPoint(box()));
  if (initial.reason) {
    el.scrollIntoView({ block: 'center', inline: 'center', behavior: 'instant' });
    initial = hitTest(clickPoint(box()));
  }
  if (initial.reason) return initial;
  const stable = await new Promise(resolve => {
    const timer = remaining === undefined ? undefined : setTimeout(() => {
      cancelAnimationFrame(frame);
      resolve();
    }, Math.max(0, remaining));
    let frame = requestAnimationFrame(() => {
      const first = box();
      frame = requestAnimationFrame(() => {
        clearTimeout(timer);
        const second = box();
        resolve(sameBox(first, second) ? second : undefined);
      });
    });
  });
  if (!el.isConnected) return { count: 0 };
  if (!stable) return blocked('element position not stable');
  if (!visible(el)) return blocked('element not visible');
  if (!enabled(el)) return blocked('element disabled');
  return { ...hitTest(clickPoint(stable)), box: stable };
}

function textQuery(value, exact = false) {
  return value instanceof RegExp ? { pattern: value.source, flags: value.flags } : { text: normalize(value), exact };
}

export class Page extends DirectPage {
  constructor(client, targetId, options, getScope) {
    super(client, targetId);
    this.options = options;
    this.getScope = getScope;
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
      if (viewport) await page.send('Emulation.setDeviceMetricsOverride', {
        ...viewport, deviceScaleFactor: 1, mobile: false,
      });
      else await page.attach();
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
    if (typeof expression === 'function') {
      expression = '0, (' + expression.toString() + ')(' + (JSON.stringify(arg) ?? 'undefined') + ')';
    }
    const { result, exceptionDetails } = await this.send('Runtime.evaluate', {
      expression, awaitPromise: true, returnByValue: true, userGesture: true,
    });
    if (exceptionDetails) throw new Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
    const special = result.unserializableValue;
    if (special?.endsWith('n')) return BigInt(special.slice(0, -1));
    return special === undefined ? result.value : Number(special);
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
    return this.page.evaluate(inspect, { selectors: this.selectors, operation, value, ...options });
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

  async #click(operation, value, { timeout = this.page.options.timeout } = {}, step) {
    const { point } = await this.#retry(async remaining => {
      const state = await this.inspect(operation, value, { remaining: Number.isFinite(remaining) ? remaining : undefined });
      if (!state.point) return state;
      await this.page.send('Input.dispatchMouseEvent', { ...state.point, type: 'mouseMoved' });
      return this.inspect(operation, value, { previous: state });
    }, timeout, step);
    if (!point) return;
    for (const type of ['mousePressed', 'mouseReleased']) {
      await this.page.send('Input.dispatchMouseEvent', { ...point, type, button: 'left', clickCount: 1 });
    }
  }

  click(options) { return this.#step('click', step => this.#click('click', undefined, options, step)); }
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
      for (const char of text) await this.page.press(char === '\n' ? 'Enter' : char === '\t' ? 'Tab' : char);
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
};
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
  async function read(probe, attribute) {
    const result = await actual.inspect('read', attribute);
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
    } : page ? {
      toHaveTitle: web('toHaveTitle', async expected => matches(await actual.title(), expected)),
      toHaveURL: web('toHaveURL', expected => matches(actual.url(),
        typeof expected === 'string' && page.options.baseURL ? new URL(expected, page.options.baseURL).href : expected)),
    } : {}),
  };
}

function compareTexts(actual, expected, contains) {
  if (!contains) return actual.length === expected.length && expected.every((text, index) => matches(actual[index], text));
  let index = 0;
  for (const text of actual) if (index < expected.length && matches(text, expected[index], true)) index++;
  return index === expected.length;
}
