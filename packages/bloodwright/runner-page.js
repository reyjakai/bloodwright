import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { readFile, stat } from 'node:fs/promises';
import { resolve as resolvePath } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { isDeepStrictEqual } from 'node:util';
import { DirectPage } from './direct-session.js';
import { operationTimeout } from './launcher.js';
import { matchesAriaSnapshot, parseAriaSnapshot } from './runner-aria.js';

function buildMotionTrackerSource(ev) {
  const q = JSON.stringify(ev + '_q');
  const p = JSON.stringify(ev + '_p');
  const h = JSON.stringify(ev + '_h');
  const ei = JSON.stringify(ev + '_i');
  const eo = JSON.stringify(ev + '_o');
  return `(() => {
  'use strict';
  if (typeof window === 'undefined' || typeof document === 'undefined') return;
  if (typeof location !== 'undefined' && location.href === 'about:blank') return;
  const _rApply = Reflect.apply;
  const _perf = window.performance;
  const _pNow = (_perf && typeof Performance !== 'undefined' && Performance.prototype.now) ? Performance.prototype.now : () => Date.now();
  const _now = () => (_perf ? _rApply(_pNow, _perf, []) : Date.now());
  const _raf = window.requestAnimationFrame;
  const _caf = window.cancelAnimationFrame;
  const _st  = window.setTimeout;
  const _ct  = window.clearTimeout;
  const _si  = window.setInterval;
  const _ci  = window.clearInterval;
  const _pd  = Event.prototype.preventDefault;
  const _sAdd = Set.prototype.add;
  const _sDel = Set.prototype.delete;
  const _sHas = Set.prototype.has;
  const _sSize = Object.getOwnPropertyDescriptor(Set.prototype, 'size').get;
  const _toLow = String.prototype.toLowerCase;
  const _slice = Array.prototype.slice;
  const _toNum = Number;
  const _isFin = Number.isFinite;
  const _addEL = typeof EventTarget !== 'undefined' ? EventTarget.prototype.addEventListener : null;
  const _hoverNames = new Set([
    'mousemove','mouseenter','mouseover','mouseleave','mouseout',
    'pointermove','pointerenter','pointerover','pointerleave','pointerout',
  ]);
  const activeRafs = new Set();
  const activeShort = new Set();
  const activeIntv = new Set();
  let lastRafAt = -1e9, lastTimerAt = -1e9, lastScrollAt = -1e9, internalDepth = 0;
  let hasHoverListener = false, hasShadow = false;
  if (typeof _addEL === 'function') {
    const wrappedAddEL = {
      addEventListener(type, listener) {
        if (internalDepth === 0) {
          if (typeof type !== 'string') hasHoverListener = true;
          else if (_rApply(_sHas, _hoverNames, [_rApply(_toLow, type, [])])) hasHoverListener = true;
        }
        return _rApply(_addEL, this, arguments);
      }
    }.addEventListener;
    EventTarget.prototype.addEventListener = wrappedAddEL;
  }
  // Track DOM0 onmouse*/onpointer* assignments across all elements, document, and window (O(1), fail-closed).
  const _hoverProps = [
    'onmousemove','onmouseenter','onmouseover','onmouseleave','onmouseout',
    'onpointermove','onpointerenter','onpointerover','onpointerleave','onpointerout',
  ];
  const _wrapDom0Host = host => {
    if (!host) return;
    for (let i = 0; i < _hoverProps.length; i++) {
      const prop = _hoverProps[i];
      const desc = Object.getOwnPropertyDescriptor(host, prop);
      if (desc && desc.configurable && typeof desc.set === 'function') {
        const origGet = desc.get;
        const origSet = desc.set;
        Object.defineProperty(host, prop, {
          configurable: true,
          enumerable: desc.enumerable,
          get: origGet,
          set(v) {
            if (v != null) hasHoverListener = true;
            return _rApply(origSet, this, [v]);
          },
        });
      }
    }
  };
  _wrapDom0Host(typeof HTMLElement !== 'undefined' && HTMLElement.prototype);
  _wrapDom0Host(typeof SVGElement !== 'undefined' && SVGElement.prototype);
  _wrapDom0Host(typeof Element !== 'undefined' && Element.prototype);
  _wrapDom0Host(typeof Document !== 'undefined' && Document.prototype);
  _wrapDom0Host(typeof Window !== 'undefined' && Window.prototype);
  _wrapDom0Host(window);
  // Fail-closed Shadow DOM tracking (covers open/closed shadow stylesheets & inline shadow attributes).
  if (typeof Element !== 'undefined') {
    const _origAttach = Element.prototype.attachShadow;
    if (typeof _origAttach === 'function') {
      Element.prototype.attachShadow = {
        attachShadow(init) {
          hasShadow = true;
          return _rApply(_origAttach, this, arguments);
        }
      }.attachShadow;
    }
    const _origSetHtml = Element.prototype.setHTMLUnsafe;
    if (typeof _origSetHtml === 'function') {
      Element.prototype.setHTMLUnsafe = {
        setHTMLUnsafe(html) {
          hasShadow = true;
          return _rApply(_origSetHtml, this, arguments);
        }
      }.setHTMLUnsafe;
    }
  }
  if (typeof _raf === 'function') {
    window.requestAnimationFrame = function(cb) {
      const recv = this == null ? window : this;
      if (internalDepth > 0 || typeof cb !== 'function') return _rApply(_raf, recv, arguments);
      let id = 0;
      id = _rApply(_raf, recv, [function(ts) {
        _rApply(_sDel, activeRafs, [id]);
        lastRafAt = _now();
        try { return cb(ts); } finally { lastRafAt = _now(); }
      }]);
      if (id) _rApply(_sAdd, activeRafs, [id | 0]);
      return id;
    };
  }
  if (typeof _caf === 'function') {
    window.cancelAnimationFrame = function(id) {
      _rApply(_sDel, activeRafs, [id | 0]);
      return _rApply(_caf, this == null ? window : this, arguments);
    };
  }
  if (typeof _st === 'function') {
    window.setTimeout = function(cb, delay) {
      const recv = this == null ? window : this;
      if (internalDepth > 0) return _rApply(_st, recv, arguments);
      const ms = arguments.length >= 2 ? _toNum(delay) : 0;
      const isShort = !_isFin(ms) || ms <= 250 || ms > 2147483647;
      if (typeof cb !== 'function') {
        if (isShort) {
          const clamped = (!_isFin(ms) || ms < 0 || ms > 2147483647) ? 0 : ms;
          const exp = _now() + clamped;
          if (exp > lastTimerAt) lastTimerAt = exp;
        }
        const fwd = _rApply(_slice, arguments, []);
        if (arguments.length >= 2) fwd[1] = ms;
        return _rApply(_st, recv, fwd);
      }
      const args = arguments.length > 2 ? _rApply(_slice, arguments, [2]) : null;
      let id = 0;
      id = _rApply(_st, recv, [function() {
        if (isShort) _rApply(_sDel, activeShort, [id]);
        lastTimerAt = _now();
        try { return args ? _rApply(cb, window, args) : _rApply(cb, window, []); } finally { lastTimerAt = _now(); }
      }, ms]);
      if (isShort && id) _rApply(_sAdd, activeShort, [id | 0]);
      return id;
    };
  }
  if (typeof _ct === 'function') {
    window.clearTimeout = function(id) {
      const n = id | 0;
      _rApply(_sDel, activeShort, [n]);
      _rApply(_sDel, activeIntv, [n]);
      return _rApply(_ct, this == null ? window : this, arguments);
    };
  }
  if (typeof _si === 'function') {
    window.setInterval = function(cb, delay) {
      const recv = this == null ? window : this;
      if (internalDepth > 0) return _rApply(_si, recv, arguments);
      const ms = arguments.length >= 2 ? _toNum(delay) : 0;
      const isShort = !_isFin(ms) || ms <= 250 || ms > 2147483647;
      let id = 0;
      if (typeof cb === 'function') {
        const args = arguments.length > 2 ? _rApply(_slice, arguments, [2]) : null;
        id = _rApply(_si, recv, [function() {
          lastTimerAt = _now();
          try { return args ? _rApply(cb, window, args) : _rApply(cb, window, []); } finally { lastTimerAt = _now(); }
        }, ms]);
      } else {
        const fwd = _rApply(_slice, arguments, []);
        if (arguments.length >= 2) fwd[1] = ms;
        id = _rApply(_si, recv, fwd);
      }
      if (isShort && id) _rApply(_sAdd, activeIntv, [id | 0]);
      return id;
    };
  }
  if (typeof _ci === 'function') {
    window.clearInterval = function(id) {
      const n = id | 0;
      _rApply(_sDel, activeIntv, [n]);
      _rApply(_sDel, activeShort, [n]);
      return _rApply(_ci, this == null ? window : this, arguments);
    };
  }
  internalDepth++;
  try {
    window.addEventListener('scroll', ev => {
      const t = ev && ev.target;
      if (t && t.nodeType === 1 && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA')) return;
      lastScrollAt = _now();
    }, { capture: true, passive: true });
    document.addEventListener(${ei}, () => { internalDepth++; });
    document.addEventListener(${eo}, () => { if (internalDepth > 0) internalDepth--; });
    document.addEventListener(${p}, ev => { _rApply(_pd, ev, []); });
    document.addEventListener(${h}, ev => { if (!hasHoverListener && !hasShadow) _rApply(_pd, ev, []); });
    document.addEventListener(${q}, ev => {
      const now = _now();
      if (document.readyState !== 'complete') return;
      if (document.fonts && document.fonts.status === 'loading') return;
      if (_rApply(_sSize, activeRafs, []) > 0 || _rApply(_sSize, activeIntv, []) > 0 || _rApply(_sSize, activeShort, []) > 0) return;
      if (now < lastRafAt || now < lastTimerAt || now < lastScrollAt) return;
      if ((now - lastRafAt) < 60 || (now - lastTimerAt) < 60 || (now - lastScrollAt) < 60) return;
      _rApply(_pd, ev, []);
    });
  } finally {
    internalDepth--;
  }
})()`;
}

// Single-pass Playwright URL glob-to-regex converter (zero ReDoS, proper * vs **, literal ?).
function globToRegex(pat) {
  let out = '^';
  for (let i = 0; i < pat.length; i++) {
    const ch = pat[i];
    if (ch === '*') {
      let stars = 1;
      while (i + 1 < pat.length && pat[i + 1] === '*') { stars++; i++; }
      if (stars >= 2) {
        if (pat[i + 1] === '/') { out += '(?:.*/)?'; i++; }
        else out += '.*';
      } else {
        out += '[^/]*';
      }
    } else if (/[.+^${}()|[\]\\?]/.test(ch)) {
      out += '\\' + ch;
    } else {
      out += ch;
    }
  }
  return new RegExp(out + '$');
}

function matchesRoutePattern(pattern, url, baseURL) {
  if (typeof pattern === 'function') {
    let parsed;
    try { parsed = new URL(url); } catch { return false; }
    return Boolean(pattern(parsed));
  }
  if (pattern instanceof RegExp) {
    pattern.lastIndex = 0;
    return pattern.test(url);
  }
  if (typeof pattern === 'string') {
    if (pattern === '*' || pattern === '**' || pattern === '**/*') return true;
    const effective = (baseURL && pattern.startsWith('/')) ? new URL(pattern, baseURL).href : pattern;
    return globToRegex(effective).test(url);
  }
  return false;
}

function sameRoutePattern(a, b) {
  if (a === b) return true;
  if (a instanceof RegExp && b instanceof RegExp) return a.source === b.source && a.flags === b.flags;
  return false;
}

const abortErrorMap = {
  aborted: 'Aborted',
  accessdenied: 'AccessDenied',
  addressunreachable: 'AddressUnreachable',
  blockedbyclient: 'BlockedByClient',
  blockedbyresponse: 'BlockedByResponse',
  connectionaborted: 'ConnectionAborted',
  connectionclosed: 'ConnectionClosed',
  connectionfailed: 'ConnectionFailed',
  connectionrefused: 'ConnectionRefused',
  connectionreset: 'ConnectionReset',
  failed: 'Failed',
  internetdisconnected: 'InternetDisconnected',
  namenotresolved: 'NameNotResolved',
  timedout: 'TimedOut',
};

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

async function inspect({ selectors, operation, value, remaining, previous, motionEv, readKey }) {
  const normalize = text => String(text ?? '').replace(/\s+/g, ' ').trim();
  const match = (text, query) => {
    text = normalize(text);
    if (query.pattern !== undefined) return new RegExp(query.pattern, query.flags).test(text);
    return query.exact ? text === query.text : text.toLowerCase().includes(query.text.toLowerCase());
  };
  const skipTextTags = new Set(['SCRIPT', 'STYLE', 'HEAD', 'META', 'LINK', 'TITLE', 'NOSCRIPT']);
  const hasBodyStyleScript = Boolean(document.body && document.body.querySelector('style,script,noscript'));
  const cleanText = el => {
    if (el.tagName === 'INPUT' && (el.type === 'button' || el.type === 'submit' || el.type === 'reset')) return el.value;
    let out = '';
    for (let c = el.firstChild; c; c = c.nextSibling) {
      if (c.nodeType === 3 || c.nodeType === 4) out += c.nodeValue || '';
      else if (c.nodeType === 1 && !skipTextTags.has(c.tagName.toUpperCase())) out += cleanText(c);
    }
    return out;
  };
  const textOf = el => (el.tagName === 'INPUT' && (el.type === 'button' || el.type === 'submit' || el.type === 'reset'))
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
    if (typeof el.checkVisibility === 'function' && el.checkVisibility({ visibilityProperty: true, checkVisibilityCSS: true })) return false;
    if (getComputedStyle(el).visibility !== 'visible') return true;
    for (let parent = el; parent; parent = parent.parentElement) {
      if (getComputedStyle(parent).display === 'none') return true;
    }
    return false;
  }
  const roleSelectors = {
    link: 'a[href],area[href],[role]',
    button: 'button,summary,input[type="button"],input[type="submit"],input[type="reset"],input[type="image"],[role]',
    textbox: 'textarea,input,[role]',
    searchbox: 'input,[role]',
    checkbox: 'input[type="checkbox"],[role]',
    radio: 'input[type="radio"],[role]',
    combobox: 'select,input[list],[role]',
    listbox: 'select,[role]',
    slider: 'input[type="range"],[role]',
    spinbutton: 'input[type="number"],[role]',
    heading: 'h1,h2,h3,h4,h5,h6,[role]',
    listitem: 'li,[role]',
    list: 'ul,ol,dl,[role]',
    option: 'option,[role]',
    status: 'output,[role]',
    table: 'table,[role]',
    row: 'tr,[role]',
    cell: 'td,[role]',
    columnheader: 'th,[role]',
    img: 'img,[role]',
    navigation: 'nav,[role]',
    main: 'main,[role]',
    article: 'article,[role]',
    complementary: 'aside,[role]',
    dialog: 'dialog,[role]',
    progressbar: 'progress,[role]',
    meter: 'meter,[role]',
    separator: 'hr,[role]',
    term: 'dt,[role]',
    definition: 'dd,[role]',
  };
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
    } else if (kind === 'testId') {
      const attrSel = '[data-testid="' + (typeof CSS !== 'undefined' && CSS.escape ? CSS.escape(query) : query.replace(/["\\]/g, '\\$&')) + '"]';
      nodes = [...new Set(nodes.flatMap(el => [...el.querySelectorAll(attrSel)]))];
    } else {
      const preSel = kind === 'placeholder' ? '[placeholder]'
        : kind === 'label' ? 'input,textarea,select,button,meter,output,progress,[aria-label],[aria-labelledby]'
        : kind === 'role' ? (Object.hasOwn(roleSelectors, query) ? roleSelectors[query] : '*')
        : '*';
      nodes = [...new Set(nodes.flatMap(el => [...el.querySelectorAll(preSel)]))].filter(el => {
        if (kind === 'role') return role(el) === query && (includeHidden || !ariaHidden(el))
          && (!name || match(accessibleName(el), name));
        if (kind === 'label') return match(label(el), query) && (el.labels?.length
          || el.hasAttribute('aria-label') || el.hasAttribute('aria-labelledby'));
        if (kind === 'placeholder') return el.hasAttribute('placeholder') && match(el.getAttribute('placeholder'), query);
        return !skipTextTags.has(el.tagName.toUpperCase()) && !el.closest('head')
          && match(hasBodyStyleScript ? cleanText(el) : textOf(el), query);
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
  if (operation === 'fileInput') {
    if (nodes.length !== 1) return nodes.length;
    const target = nodes[0];
    if (target.tagName !== 'INPUT' || (target.type || '').toLowerCase() !== 'file') {
      throw new Error('Node is not an HTMLInputElement of type file');
    }
    if (value > 1 && !target.multiple) {
      throw new Error('Non-multiple file input can only accept single file');
    }
    return target;
  }
  if (nodes.length !== 1) return { count: nodes.length };
  const [el] = nodes;
  if (operation === 'css') {
    const style = getComputedStyle(el);
    return { count: 1, css: style.getPropertyValue(value) || String(style[value] ?? '') };
  }
  if (operation === 'read') {
    if (readKey === 'text') return { count: 1, text: textOf(el) };
    if (readKey === 'checked') return { count: 1, checked: checked(el) };
    if (readKey === 'enabled') return { count: 1, enabled: enabled(el) };
    if (readKey === 'focused') return { count: 1, focused: el.getRootNode().activeElement === el };
    if (readKey === 'empty') return { count: 1, empty: el.matches('input,textarea') ? el.value === '' : !el.textContent?.trim() };
    if (readKey === 'value') return { count: 1, value: el.matches('input,textarea,select') ? el.value : undefined };
    if (readKey === 'attribute') return { count: 1, attribute: value === undefined ? undefined : el.getAttribute(value) };
    if (readKey === 'innerText') return { count: 1, innerText: el.innerText ?? textOf(el) };
    if (readKey === 'box') {
      const { x, y, width, height } = el.getBoundingClientRect();
      return { count: 1, box: el.getClientRects().length && getComputedStyle(el).visibility === 'visible' ? { x, y, width, height } : null };
    }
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
    if (checked(el) === value) return { count: 1, alreadyMatched: true };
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
  const probeDocMotion = doc => {
    if (!motionEv || !doc) return 0;
    const present = new Event(motionEv + '_p', { cancelable: true });
    doc.dispatchEvent(present);
    if (!present.defaultPrevented) return 0;
    if (doc.readyState !== 'complete') return -1;
    if (doc.fonts && doc.fonts.status === 'loading') return -1;
    const ev = new Event(motionEv + '_q', { cancelable: true });
    doc.dispatchEvent(ev);
    return ev.defaultPrevented ? 1 : -1;
  };
  const probeTreeMotion = node => {
    let w = node.ownerDocument && node.ownerDocument.defaultView;
    let sawTracked = false;
    while (w) {
      const st = probeDocMotion(w.document);
      if (st < 0) return -1;
      if (st === 1) sawTracked = true;
      if (w === window.top) break;
      if (!w.frameElement) return -1;
      try { w = w.parent; } catch { return -1; }
    }
    return sawTracked ? 1 : 0;
  };
  const noHoverEffect = (node, hitPoint) => {
    if (!motionEv) return false;
    const hoverProps = ['onmousemove', 'onmouseenter', 'onmouseover', 'onmouseleave', 'onmouseout',
      'onpointermove', 'onpointerenter', 'onpointerover', 'onpointerleave', 'onpointerout'];
    const hoverAttrSel = '[onmousemove],[onmouseenter],[onmouseover],[onmouseleave],[onmouseout],'
      + '[onpointermove],[onpointerenter],[onpointerover],[onpointerleave],[onpointerout]';
    // Strictly paint-only CSS properties that cannot change geometry, layout, visibility, hit-test,
    // stacking context, or pointer-events when mouseMoved transitions :hover right before mousePressed.
    // Note: SVG fill/stroke are intentionally excluded because pointer-events:visiblePainted depends on them.
    const safeHoverProps = new Set([
      'color', 'background-color',
      'border-color', 'border-top-color', 'border-right-color', 'border-bottom-color', 'border-left-color',
      'outline-color',
      'text-decoration', 'text-decoration-line', 'text-decoration-color', 'text-decoration-style', 'text-decoration-thickness',
      'caret-color', 'cursor', 'accent-color',
    ]);
    const isPaintOnlyStyle = style => {
      if (!style) return false;
      for (let i = 0; i < style.length; i++) {
        const prop = style[i];
        if (!prop || prop.startsWith('--') || !safeHoverProps.has(prop)) return false;
      }
      return true;
    };
    const splitTopComma = sel => {
      const parts = [];
      let cur = '', q = '', esc = false, pd = 0, bd = 0;
      for (let i = 0; i < sel.length; i++) {
        const ch = sel[i];
        if (esc) { cur += ch; esc = false; continue; }
        if (ch === '\\') { cur += ch; esc = true; continue; }
        if (q) { cur += ch; if (ch === q) q = ''; continue; }
        if (ch === '"' || ch === "'") { cur += ch; q = ch; continue; }
        if (ch === '(') pd++; else if (ch === ')') pd--;
        else if (ch === '[') bd++; else if (ch === ']') bd--;
        if (pd === 0 && bd === 0 && ch === ',') { parts.push(cur.trim()); cur = ''; continue; }
        cur += ch;
      }
      if (cur.trim()) parts.push(cur.trim());
      return parts;
    };
    // Extract the hover-host compound selector up to :hover; returns null (fail-closed) on any
    // complex/nested/functional :hover (e.g. :has(:hover), :not(:hover), multiple :hover).
    const extractHoverHost = sel => {
      let q = '', esc = false, pd = 0, bd = 0, hitIdx = -1;
      for (let i = 0; i < sel.length; i++) {
        const ch = sel[i];
        if (esc) { esc = false; continue; }
        if (ch === '\\') { esc = true; continue; }
        if (q) { if (ch === q) q = ''; continue; }
        if (ch === '"' || ch === "'") { q = ch; continue; }
        if (ch === '(') pd++; else if (ch === ')') pd--;
        else if (ch === '[') bd++; else if (ch === ']') bd--;
        if (ch === ':' && /^:hover(?![a-z0-9_-])/i.test(sel.slice(i))) {
          if (pd !== 0 || bd !== 0 || hitIdx !== -1) return null;
          hitIdx = i;
        }
      }
      if (hitIdx === -1) return '';
      const prefix = sel.slice(0, hitIdx).trim();
      if (!prefix || /[\s>+~]$/.test(prefix)) return '*';
      return prefix;
    };
    const startNode = (hitPoint && document.elementFromPoint(hitPoint.x, hitPoint.y)) || node;
    const affectedSet = new Set();
    const addChain = el => {
      for (let cur = el; cur && cur.nodeType === 1; ) {
        if (cur.shadowRoot) return false;
        for (let i = 0; i < hoverProps.length; i++) {
          if (cur[hoverProps[i]] != null) return false;
        }
        affectedSet.add(cur);
        cur = cur.assignedSlot || cur.parentElement || (cur.getRootNode && cur.getRootNode().host) || null;
      }
      return true;
    };
    if (!addChain(startNode)) return false;
    // Also include every element currently matching :hover so un-hovering a previously hovered
    // element (e.g. an expanded hover menu above the button) fails closed accurately!
    const targetDoc = node.ownerDocument;
    if (targetDoc) {
      const prevHovered = targetDoc.querySelectorAll(':hover');
      for (let i = 0; i < prevHovered.length; i++) {
        if (!addChain(prevHovered[i])) return false;
      }
    }
    const affectedNodes = [...affectedSet];
    let w = node.ownerDocument && node.ownerDocument.defaultView;
    let rulesLeft = 400;
    const matchesAnyAffected = hostSel => {
      if (hostSel === '*') return true;
      for (let i = 0; i < affectedNodes.length; i++) {
        try {
          if (affectedNodes[i].matches(hostSel)) return true;
        } catch {
          return true; // fail closed on unparseable selector
        }
      }
      return false;
    };
    const scanSheet = (sheet, isTopDoc, inHoverScope) => {
      if (!sheet) return false;
      let rules;
      try { rules = sheet.cssRules; } catch { return false; }
      return scanRules(rules, isTopDoc, inHoverScope);
    };
    const scanRules = (rules, isTopDoc, inHoverScope) => {
      if (!rules) return true;
      for (let i = 0; i < rules.length; i++) {
        if (--rulesLeft < 0) return false;
        const r = rules[i];
        if (r.type === 3 || ('href' in r && 'styleSheet' in r)) {
          if (!scanSheet(r.styleSheet, isTopDoc, inHoverScope)) return false;
          continue;
        }
        // Fail closed on @scope rules containing :hover in start or end selectors
        if (('start' in r || 'end' in r) && (/:hover\b/i.test(r.start || '') || /:hover\b/i.test(r.end || ''))) {
          return false;
        }
        if (inHoverScope && r.style && !isPaintOnlyStyle(r.style)) return false;
        const hasNested = Boolean(r.cssRules && r.cssRules.length > 0);
        let childHoverScope = inHoverScope;
        if (r.selectorText && /:hover\b/i.test(r.selectorText)) {
          const selfSafe = isPaintOnlyStyle(r.style);
          if (!selfSafe || hasNested) {
            if (!isTopDoc) return false;
            let matchedHost = false;
            const parts = splitTopComma(r.selectorText);
            for (let p = 0; p < parts.length; p++) {
              if (!/:hover\b/i.test(parts[p])) continue;
              const hostSel = extractHoverHost(parts[p]);
              if (hostSel === null || matchesAnyAffected(hostSel)) {
                matchedHost = true;
                break;
              }
            }
            if (matchedHost) {
              if (!selfSafe) return false;
              childHoverScope = true;
            }
          }
        }
        if (hasNested && !scanRules(r.cssRules, isTopDoc, childHoverScope)) return false;
      }
      return true;
    };
    while (w) {
      const doc = w.document;
      if (!doc) return false;
      const isTargetDoc = (doc === node.ownerDocument);
      const hEv = new Event(motionEv + '_h', { cancelable: true });
      doc.dispatchEvent(hEv);
      if (!hEv.defaultPrevented) return false;
      for (let i = 0; i < hoverProps.length; i++) {
        const k = hoverProps[i];
        if (w[k] != null || doc[k] != null) return false;
      }
      if (doc.querySelector(hoverAttrSel)) return false;
      // Fail closed if any declarative Shadow DOM exists anywhere in the document.
      if (doc.querySelector('template[shadowrootmode]')) return false;
      const sheets = doc.styleSheets;
      if (sheets) {
        for (let i = 0; i < sheets.length; i++) {
          if (!scanSheet(sheets[i], isTargetDoc, false)) return false;
        }
      }
      const adopted = doc.adoptedStyleSheets;
      if (adopted) {
        for (let i = 0; i < adopted.length; i++) {
          if (!scanSheet(adopted[i], isTargetDoc, false)) return false;
        }
      }
      if (w === window.top) break;
      if (!w.frameElement) return false;
      try { w = w.parent; } catch { return false; }
    }
    return true;
  };
  const finishStability = (stable, fast = false) => {
    if (!el.isConnected) return { count: 0 };
    if (!stable) return blocked('element position not stable');
    if (!visible(el)) return blocked('element not visible');
    if (operation !== 'hover' && !enabled(el)) return blocked('element disabled');
    const res = { ...hitTest(clickPoint(stable)), box: stable };
    if (fast && res.point && (operation === 'click' || operation === 'check') && noHoverEffect(el, res.point)) {
      res.fastPipeline = true;
    }
    return res;
  };
  const animBefore = hasAnim(el);
  const treeMotion = probeTreeMotion(el);
  if (!scrolled && !animBefore && treeMotion === 1) {
    return finishStability(box(), true);
  }
  const enterInt = () => { if (motionEv) document.dispatchEvent(new Event(motionEv + '_i')); };
  const exitInt = () => { if (motionEv) document.dispatchEvent(new Event(motionEv + '_o')); };
  const internalRaf = cb => { enterInt(); try { return requestAnimationFrame(cb); } finally { exitInt(); } };
  const internalSt = (cb, ms) => { enterInt(); try { return setTimeout(cb, ms); } finally { exitInt(); } };
  return new Promise(resolve => {
    // When motion tracker proved active motion (treeMotion === -1), always require 2 full rAFs
    // (catches setTimeout(12ms) / rAF / setInterval animations). When tracker is absent (treeMotion === 0,
    // e.g. setContent without goto), preserve the 1-rAF initialBox path.
    const initialBox = (!scrolled && !animBefore && treeMotion === 0) ? box() : undefined;
    const timer = remaining === undefined ? undefined : internalSt(() => {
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
        frame = internalRaf(() => {
          clearTimeout(timer);
          const third = box();
          resolve(sameBox(second, third) ? third : undefined);
        });
        return;
      }
      clearTimeout(timer);
      resolve(second);
    };
    let frame = internalRaf(() => {
      if (initialBox) compare(initialBox);
      else {
        const first = box();
        frame = internalRaf(() => compare(first));
      }
    });
  }).then(finishStability);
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

  async click(x, y, { button, clickCount = 1, delay: hold = 0, fastPipeline = false } = {}) {
    const btn = button === undefined ? 'left' : button;
    if (!hold && (clickCount === 1 || (fastPipeline && clickCount === 2)) && Object.hasOwn(buttonBits, btn)) {
      const moveBtn = Object.keys(buttonBits).find(name => this.#buttons & buttonBits[name]) ?? 'none';
      let buttons = this.#buttons;
      const cmds = [
        ['Input.dispatchMouseEvent', { x, y, type: 'mouseMoved', buttons, button: moveBtn }],
      ];
      for (let count = 1; count <= clickCount; count++) {
        buttons |= buttonBits[btn];
        cmds.push(['Input.dispatchMouseEvent', { x, y, type: 'mousePressed', buttons, button: btn, clickCount: count }]);
        buttons &= ~buttonBits[btn];
        cmds.push(['Input.dispatchMouseEvent', { x, y, type: 'mouseReleased', buttons, button: btn, clickCount: count }]);
      }
      await this.page.sendBatch(cmds);
      this.#x = x;
      this.#y = y;
      this.#buttons = buttons;
      return;
    }
    await this.move(x, y);
    for (let count = 1; count <= clickCount; count++) {
      await this.down({ button, clickCount: count });
      if (hold) await delay(hold, undefined, { signal: this.page.signal });
      await this.up({ button, clickCount: count });
    }
  }

  async downUp({ button = 'left', clickCount = 1 } = {}) {
    let buttons = this.#buttons | buttonBits[button];
    const downParams = { x: this.#x, y: this.#y, type: 'mousePressed', buttons, button, clickCount };
    buttons &= ~buttonBits[button];
    const upParams = { x: this.#x, y: this.#y, type: 'mouseReleased', buttons, button, clickCount };
    await this.page.sendBatch([
      ['Input.dispatchMouseEvent', downParams],
      ['Input.dispatchMouseEvent', upParams],
    ]);
    this.#buttons = buttons;
  }

  dblclick(x, y, options) { return this.click(x, y, { ...options, clickCount: 2 }); }
  wheel(deltaX, deltaY) { return this.#dispatch('mouseWheel', { deltaX, deltaY }); }
  hasPressedButtons() { return this.#buttons !== 0; }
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
const isoInspectorSource = "if(typeof location!=='undefined'&&location.href==='about:blank'){}else{globalThis.__bwInspect=" + inspectSource + ';}';
const callInspector = 'function (args) { return (0, this)(args); }';
const warmRendererJs = `(() => {
  try {
    if (typeof OffscreenCanvas === 'function') {
      const c = new OffscreenCanvas(16, 16).getContext('2d');
      if (c) {
        for (const f of ['14px sans-serif','700 14px sans-serif','14px system-ui','14px "Segoe UI"','14px Arial','14px monospace']) {
          c.font = f; c.measureText('Hello World 0123456789');
        }
      }
    }
    if (document && document.body) {
      const d = document.createElement('div');
      d.innerHTML = '<h1>H</h1><p>p</p><form><input value="x"><input type="checkbox"><button>B</button><select><option>O</option></select></form><ul><li>L</li></ul>';
      document.body.appendChild(d);
      void d.offsetHeight;
      d.remove();
    }
  } catch {}
  return 1;
})()`;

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
  #routes = [];
  #fetchEnabled = false;
  #fetchSync = Promise.resolve();
  #motionEv = '_m' + randomBytes(5).toString('hex');
  #motionPromise;
  #tainted = false;
  #motionInstalled = false;
  #isoWorld = '__bw_iso_' + randomBytes(5).toString('hex');
  #isoInstalled = false;
  #isoContextId;
  #isoCreating;

  constructor(client, targetId, options, getScope) {
    super(client, targetId);
    this.options = options;
    this.getScope = getScope;
    this.mouse = new Mouse(this);
    this.media = {};
    this.on('protocol', (method, params) => {
      if (method === 'Runtime.executionContextCreated') {
        const ctx = params?.context;
        if (ctx?.name === this.#isoWorld && ctx.auxData?.isDefault === false
            && ctx.auxData?.frameId === this.sessionInfo().frameId) {
          this.#isoContextId = ctx.id;
        }
      } else if (method === 'Runtime.executionContextDestroyed') {
        if (params?.executionContextId === this.#isoContextId) {
          this.#isoContextId = undefined;
          this.#isoCreating = undefined;
        }
      } else if (method === 'Runtime.executionContextsCleared') {
        const inspector = this.#inspector;
        this.#inspector = undefined;
        this.#isoContextId = undefined;
        this.#isoCreating = undefined;
        if (inspector) void inspector.then(id => this.release(id), () => {});
      } else if (method === 'Page.frameNavigated' && !params.frame.parentId) {
        const inspector = this.#inspector;
        this.#inspector = undefined;
        if (inspector) void inspector.then(id => this.release(id), () => {});
      } else if (method === 'Fetch.requestPaused') {
        void this.#handleFetchPaused(params);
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
      await client.send('Target.closeTarget', { targetId }).catch(() => {});
      throw error;
    }
  }

  static fromSession(client, targetId, sessionId, frameId, options, getScope, motionEv, motionPromise, isoWorld, isoInstalled) {
    const page = new Page(client, targetId, options, getScope);
    if (options.colorScheme !== undefined) page.media.colorScheme = options.colorScheme;
    if (options.reducedMotion !== undefined) page.media.reducedMotion = options.reducedMotion;
    if (motionEv) page.#motionEv = motionEv;
    if (motionPromise) {
      page.#motionInstalled = true;
      page.#motionPromise = motionPromise;
    }
    if (isoWorld) {
      page.#isoWorld = isoWorld;
      page.#isoInstalled = Boolean(isoInstalled);
    }
    page.attachExisting(sessionId, frameId, 'about:blank');
    return page;
  }

  static async resetForRecycle(client, browserContextId, targetId, sessionId, frameId, origins = []) {
    // Hard 2s budget across the ENTIRE reset (prevents 30s hangs on stuck dialogs / beforeunload / dead renderers).
    let currentFrameId = frameId;
    const { promise: loaded, resolve: onLoaded, reject: onLoadErr } = Promise.withResolvers();
    void loaded.catch(() => {});
    let loaderId;
    let sawLoad = false;
    const seenLoaders = new Set();
    let timedOut = false;
    const { promise: deadlinePromise, reject: onDeadline } = Promise.withResolvers();
    void deadlinePromise.catch(() => {});
    const timer = setTimeout(() => {
      timedOut = true;
      const err = new Error('Recycle timed out');
      onLoadErr(err);
      onDeadline(err);
    }, 2000);
    const onEvent = msg => {
      if (msg.sessionId !== sessionId) return;
      if (msg.method === 'Page.javascriptDialogOpening') {
        // Auto-accept beforeunload and auto-dismiss any other lingering modal dialog so navigation never stalls.
        const accept = msg.params?.type === 'beforeunload';
        void client.send('Page.handleJavaScriptDialog', { accept }, sessionId).catch(() => {});
      } else if (msg.method === 'Page.frameNavigated' && !msg.params.frame?.parentId) {
        currentFrameId = msg.params.frame.id;
      } else if (msg.method === 'Page.lifecycleEvent' && msg.params.frameId === currentFrameId && msg.params.name === 'load') {
        if (loaderId) {
          if (msg.params.loaderId === loaderId) { sawLoad = true; onLoaded(); }
        } else {
          seenLoaders.add(msg.params.loaderId);
        }
      }
    };
    const onDisc = () => {
      const err = new Error('CDP disconnected during recycle');
      onLoadErr(err);
      onDeadline(err);
    };
    client.on('event', onEvent);
    client.once('disconnect', onDisc);
    try {
      const runReset = async () => {
        const runBatch = (cmds, opts) => (typeof client.sendBatch === 'function'
          ? client.sendBatch(cmds, opts)
          : (opts?.settled ? Promise.allSettled : Promise.all).call(Promise, cmds.map(([m, p, s]) => client.send(m, p, s))));
        // Clear current origin's sessionStorage right before navigating to about:blank (1 coalesced packet, FIFO order).
        const [, navOutcome] = await runBatch([
          ['Runtime.evaluate', { expression: 'try{sessionStorage.clear();}catch{}' }, sessionId],
          ['Page.navigate', { url: 'about:blank' }, sessionId],
        ], { settled: true });
        if (navOutcome.status === 'rejected') throw navOutcome.reason;
        const nav = navOutcome.value;
        if (nav?.errorText) throw new Error(nav.errorText);
        loaderId = nav?.loaderId;
        if (loaderId && !sawLoad && !seenLoaders.has(loaderId)) await loaded;
        if (timedOut) throw new Error('Recycle timed out');
        // Clear window.name in the FRESH about:blank realm (immune to shadowed/non-writable window.name or pagehide).
        // Use storageTypes: 'all' so StorageBuckets, Interest Groups, Attribution Reporting, etc. never leak across tests.
        const clearBatch = [
          ['Runtime.evaluate', { expression: "window.name = ''" }, sessionId],
          ...origins.map(origin => ['Storage.clearDataForOrigin', { origin, storageTypes: 'all' }, sessionId]),
          ['Storage.clearCookies', { browserContextId }],
          ['Network.clearBrowserCache', {}, sessionId],
          ['Browser.resetPermissions', { browserContextId }],
          ['Page.resetNavigationHistory', {}, sessionId],
          ['Target.getTargets', {}],
        ];
        const results = await runBatch(clearBatch);
        const targets = results.at(-1)?.targetInfos ?? [];
        const ctxTargets = targets.filter(t => t.browserContextId === browserContextId);
        if (ctxTargets.length !== 1 || ctxTargets[0].targetId !== targetId || ctxTargets[0].type !== 'page') {
          throw new Error('BrowserContext had unexpected targets during recycle');
        }
        return { frameId: currentFrameId };
      };
      return await Promise.race([runReset(), deadlinePromise]);
    } finally {
      clearTimeout(timer);
      client.off('event', onEvent);
      client.off('disconnect', onDisc);
    }
  }

  isRecyclable() {
    if (this.#tainted || this.isClosed() || !this.#isChromium()) return false;
    if (this.mouse.hasPressedButtons()) return false;
    if (this.#routes.length > 0 || this.#fetchEnabled) return false;
    if (Object.hasOwn(this.client, 'send')) return false;
    const { sessionId, frameId, sawSubframe } = this.sessionInfo();
    if (sawSubframe) return false;
    return Boolean(sessionId && frameId);
  }

  recycleDescriptor() {
    const { sessionId, frameId, origins } = this.sessionInfo();
    return {
      targetId: this.targetId,
      sessionId,
      frameId,
      origins,
      motionEv: this.#motionEv,
      motionPromise: this.#motionPromise ?? null,
      isoWorld: this.#isoWorld,
      isoInstalled: this.#isoInstalled,
    };
  }

  async prewarmRenderer() {
    if (!this.#isChromium() || this.isClosed()) return;
    await this.#safeSend('Runtime.evaluate', { expression: warmRendererJs, returnByValue: true });
  }

  async close() {
    this.#tainted = true;
    return super.close();
  }
  async #safeSend(method, params) {
    if (this.isClosed()) return;
    try {
      await super.send(method, params);
    } catch {
      // Ignore teardown / target-closed CDP errors on background route/cleanup calls
    }
  }

  async #safeRelease(objectId) {
    if (!objectId || this.isClosed()) return;
    await this.#safeSend('Runtime.releaseObject', { objectId });
  }

  #isChromium() {
    return this.options.engine !== 'blood'
      && !/(?:^|[\\/])blood-browser(?:\.exe)?$/i.test(this.options.executablePath ?? '');
  }

  #ensureMotionTracker() {
    if (!this.#isChromium()) return Promise.resolve();
    if (!this.#motionPromise) {
      // Pipeline main-world zero-global motion tracker + isolated-world persistent inspector in 1 coalesced packet!
      const p = this.sendBatch([
        ['Page.addScriptToEvaluateOnNewDocument', {
          source: buildMotionTrackerSource(this.#motionEv),
        }],
        ['Page.addScriptToEvaluateOnNewDocument', {
          source: isoInspectorSource,
          worldName: this.#isoWorld,
        }],
      ]).then(() => {
        this.#motionInstalled = true;
        this.#isoInstalled = true;
      }, err => {
        if (this.#motionPromise === p) this.#motionPromise = undefined;
        throw err;
      });
      this.#motionPromise = p;
    }
    return this.#motionPromise;
  }

  prewarmMotionTracker() {
    return this.#ensureMotionTracker().catch(() => {});
  }

  async #handleFetchPaused(params) {
    const { requestId, request, resourceType } = params ?? {};
    if (!requestId) return;
    const url = request?.url ?? '';
    let settled = false;
    try {
      const baseURL = this.options.baseURL;
      const matching = [];
      for (let i = this.#routes.length - 1; i >= 0; i--) {
        let hit = false;
        try { hit = matchesRoutePattern(this.#routes[i].pattern, url, baseURL); } catch { hit = false; }
        if (hit) matching.push(this.#routes[i]);
      }
      if (matching.length === 0) {
        settled = true;
        await this.#safeSend('Fetch.continueRequest', { requestId });
        return;
      }
      const rawHeaders = request?.headers ?? {};
      const lowerHeaders = Object.fromEntries(Object.entries(rawHeaders).map(([k, v]) => [k.toLowerCase(), String(v)]));
      const reqObj = {
        url: () => url,
        method: () => request?.method ?? 'GET',
        headers: () => ({ ...lowerHeaders }),
        postData: () => request?.postData ?? null,
        resourceType: () => (resourceType ?? '').toLowerCase(),
      };
      const continueRequest = async (overrides = {}) => {
        if (settled) return;
        const req = { requestId };
        if (overrides.url) req.url = overrides.url;
        if (overrides.method) req.method = overrides.method;
        if (overrides.postData !== undefined) {
          const buf = Buffer.isBuffer(overrides.postData) ? overrides.postData
            : overrides.postData instanceof Uint8Array ? Buffer.from(overrides.postData.buffer, overrides.postData.byteOffset, overrides.postData.byteLength)
            : Buffer.from(String(overrides.postData));
          req.postData = buf.toString('base64');
        }
        if (overrides.headers) {
          req.headers = Object.entries(overrides.headers).map(([name, value]) => ({ name, value: String(value) }));
        }
        settled = true;
        await this.#safeSend('Fetch.continueRequest', req);
      };
      const abortRequest = async (errorCode = 'failed') => {
        if (settled) return;
        const errorReason = abortErrorMap[String(errorCode).toLowerCase()] ?? 'Failed';
        settled = true;
        await this.#safeSend('Fetch.failRequest', { requestId, errorReason });
      };
      const fulfillRequest = async ({ status = 200, headers = {}, contentType, body = '', json } = {}) => {
        if (settled) return;
        const hdrs = { ...headers };
        let payload = body;
        if (json !== undefined) {
          payload = JSON.stringify(json);
          if (!Object.keys(hdrs).some(k => k.toLowerCase() === 'content-type')) hdrs['content-type'] = 'application/json';
        }
        if (contentType) {
          for (const k of Object.keys(hdrs)) {
            if (k.toLowerCase() === 'content-type') delete hdrs[k];
          }
          hdrs['content-type'] = contentType;
        }
        const responseHeaders = Object.entries(hdrs).map(([name, value]) => ({ name, value: String(value) }));
        const raw = Buffer.isBuffer(payload) ? payload
          : payload instanceof Uint8Array ? Buffer.from(payload.buffer, payload.byteOffset, payload.byteLength)
          : Buffer.from(String(payload));
        const b64 = raw.toString('base64');
        settled = true;
        await this.#safeSend('Fetch.fulfillRequest', {
          requestId, responseCode: status, responseHeaders, body: b64,
        });
      };

      let idx = 0;
      const runNext = async () => {
        if (settled) return;
        if (idx >= matching.length) {
          await continueRequest();
          return;
        }
        const entry = matching[idx++];
        let fellBack = false;
        const route = {
          request: () => reqObj,
          abort: abortRequest,
          continue: continueRequest,
          fulfill: fulfillRequest,
          fallback: async () => {
            if (settled || fellBack) return;
            fellBack = true;
            await runNext();
          },
        };
        try {
          await entry.handler(route, reqObj);
        } catch (err) {
          if (this.listenerCount('pageerror') > 0) this.emit('pageerror', err);
          if (!settled) await abortRequest('failed');
          return;
        }
        if (!settled && !fellBack) await continueRequest();
      };
      await runNext();
    } catch {
      if (!settled) await this.#safeSend('Fetch.failRequest', { requestId, errorReason: 'Failed' });
    }
  }

  #syncFetchState() {
    const run = async () => {
      if (this.isClosed()) return;
      const want = this.#routes.length > 0;
      if (want && !this.#fetchEnabled) {
        await super.send('Fetch.enable', { patterns: [{ urlPattern: '*' }] });
        this.#fetchEnabled = true;
      } else if (!want && this.#fetchEnabled) {
        await this.#safeSend('Fetch.disable', {});
        this.#fetchEnabled = false;
      }
    };
    const next = this.#fetchSync.then(run, run);
    this.#fetchSync = next.catch(() => {});
    return next;
  }

  async route(pattern, handler) {
    if (typeof handler !== 'function') throw new TypeError('Route handler must be a function');
    this.#tainted = true;
    const entry = { pattern, handler };
    this.#routes.push(entry);
    try {
      await this.#syncFetchState();
    } catch (error) {
      const i = this.#routes.indexOf(entry);
      if (i >= 0) this.#routes.splice(i, 1);
      throw error;
    }
  }

  async unroute(pattern, handler) {
    this.#routes = this.#routes.filter(r => !sameRoutePattern(r.pattern, pattern) || (handler && r.handler !== handler));
    await this.#syncFetchState();
  }

  send(method, params) {
    this.signal?.throwIfAborted();
    return super.send(method, params);
  }

  sendBatch(commands) {
    this.signal?.throwIfAborted();
    return super.sendBatch(commands);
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

  async #ensureIsoContext() {
    if (this.#isoContextId !== undefined) return this.#isoContextId;
    if (!this.#isoCreating) {
      const creating = (async () => {
        const frameId = this.sessionInfo().frameId;
        const { executionContextId } = await this.send('Page.createIsolatedWorld', {
          frameId, worldName: this.#isoWorld,
        });
        await this.send('Runtime.evaluate', {
          contextId: executionContextId,
          expression: 'if (!globalThis.__bwInspect) { ' + isoInspectorSource + ' }',
          returnByValue: true,
        });
        if (this.#isoCreating === creating) this.#isoContextId = executionContextId;
        return executionContextId;
      })().finally(() => {
        if (this.#isoCreating === creating) this.#isoCreating = undefined;
      });
      this.#isoCreating = creating;
    }
    return this.#isoCreating;
  }

  async inspect(args, { returnByValue = true, userGesture = true } = {}) {
    const payload = this.#motionPromise ? { ...args, motionEv: this.#motionEv } : args;
    // Fast path: run value-returning inspect() in the persistent isolated world on navigated pages
    // (0 extra RTTs after goto, 0 main-world globals, immune to page prototype pollution).
    // Keep main-world path on bare about:blank (e.g. setContent without goto), RemoteObject ops, and non-Chromium.
    if (returnByValue && this.#isoInstalled && this.#isChromium() && this.url() !== 'about:blank') {
      const expr = 'globalThis.__bwInspect ? globalThis.__bwInspect(' + JSON.stringify(payload) + ') : { __needIso: true }';
      for (let attempt = 0; attempt < 2; attempt++) {
        let contextId = this.#isoContextId;
        if (contextId === undefined) {
          try { contextId = await this.#ensureIsoContext(); }
          catch { break; }
        }
        let response;
        try {
          response = await this.send('Runtime.evaluate', {
            contextId, expression: expr, awaitPromise: true, returnByValue: true, userGesture,
          });
        } catch (error) {
          if (this.#isoContextId === contextId) this.#isoContextId = undefined;
          if (!attempt && /Could not find object with given id|Cannot find context with|Execution context was destroyed/.test(error.message)) {
            continue;
          }
          throw error;
        }
        if (response.exceptionDetails) throw thrown(response.exceptionDetails);
        const val = decode(response.result);
        if (val && typeof val === 'object' && val.__needIso) {
          if (this.#isoContextId === contextId) this.#isoContextId = undefined;
          try {
            await this.send('Runtime.evaluate', { contextId, expression: isoInspectorSource, returnByValue: true });
            if (this.#isoContextId === undefined) this.#isoContextId = contextId;
          } catch {
            if (this.#isoContextId === contextId) this.#isoContextId = undefined;
          }
          continue;
        }
        return val;
      }
    }
    for (let attempt = 0; ; attempt++) {
      const inspector = this.#inspector ??= this.#installInspector();
      let response;
      try {
        response = await this.send('Runtime.callFunctionOn', {
          objectId: await inspector, functionDeclaration: callInspector,
          arguments: [{ value: payload }], awaitPromise: true, returnByValue, userGesture,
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
    this.#tainted = true;
    Object.assign(this.media, Object.fromEntries(Object.entries(options).filter(([, value]) => value !== undefined)));
    await this.send('Emulation.setEmulatedMedia', mediaParams(this.media));
  }

  async setViewportSize({ width, height }) {
    this.#tainted = true;
    await this.send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });
  }

  async addInitScript(script, arg) {
    this.#tainted = true;
    if (typeof script === 'object') script = script.content ?? await readFile(script.path, 'utf8');
    // Ensure motion tracker registers BEFORE user init scripts so their timers/rAFs are tracked too
    await this.#ensureMotionTracker().catch(() => {});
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
      const state = await this.evaluate((html) => {
        document.open();
        document.write(html);
        document.close();
        return document.readyState;
      }, html);
      if (state !== 'complete') {
        await poll(async () => await this.evaluate('document.readyState') === 'complete' || undefined,
          timeout, 'Timed out waiting for page content to load', this.signal);
      }
    });
  }

  goto(url, { timeout = this.options.timeout } = {}) {
    const targetUrl = this.options.baseURL ? new URL(url, this.options.baseURL).href : url;
    return this.trackStep('page.goto()', async () => {
      if (this.#isChromium()) {
        // Pipeline zero-global motion tracker right before Page.navigate (0 extra RTTs, runs from byte 0).
        const install = this.#ensureMotionTracker().catch(() => {});
        await Promise.all([install, super.goto(targetUrl, { timeout })]);
        return;
      }
      await super.goto(targetUrl, { timeout });
    });
  }

  releaseObjectSafe(objectId) { return this.#safeRelease(objectId); }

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

  #find(operation, value, { timeout = this.page.options.timeout, readKey } = {}, step) {
    return this.#retry(() => this.inspect(operation, value, readKey ? { readKey } : undefined), timeout, step);
  }

  async #click(operation, value, { timeout = this.page.options.timeout, delay: hold = 0, clickCount = 1, button = 'left' } = {}, step) {
    const deadline = hold && timeout ? performance.now() + timeout : Infinity;
    const canFast = (operation === 'click' || operation === 'check') && hold === 0
      && (clickCount === 1 || (operation === 'click' && clickCount === 2))
      && Object.hasOwn(buttonBits, button);
    const { point, fastPipeline, alreadyMatched } = await this.#retry(async remaining => {
      const state = await this.inspect(operation, value, { remaining: Number.isFinite(remaining) ? remaining : undefined });
      if (!state.point) return state;
      if (canFast && state.fastPipeline) return state;
      await this.page.mouse.move(state.point.x, state.point.y);
      const moved = await this.inspect(operation, value, { previous: state });
      // Hovering is complete once the pointer arrives, even if that removed the target.
      return operation === 'hover' && moved.count === 0 ? state : moved;
    }, timeout, step);
    if (!point || operation === 'hover') return Boolean(alreadyMatched);
    const { mouse } = this.page;
    if (canFast && fastPipeline) {
      await mouse.click(point.x, point.y, { button, clickCount, fastPipeline: true });
      return false;
    }
    if (operation === 'click' && hold === 0 && clickCount === 1 && Object.hasOwn(buttonBits, button)) {
      await mouse.downUp({ button });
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
    return false;
  }

  click(options) { return this.#step('click', async step => { await this.#click('click', undefined, options, step); }); }
  dblclick(options) { return this.#step('dblclick', async step => { await this.#click('click', undefined, { ...options, clickCount: 2 }, step); }); }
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
  hover(options) { return this.#step('hover', async step => { await this.#click('hover', undefined, options, step); }); }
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

  setInputFiles(files, { timeout = this.page.options.timeout } = {}) {
    return this.#step('setInputFiles', async step => {
      const rawList = Array.isArray(files) ? files : [files];
      const list = rawList.map(p => {
        if (typeof p !== 'string' || !p.trim()) {
          throw new TypeError('setInputFiles requires non-empty string file paths');
        }
        return resolvePath(p);
      });
      for (const filePath of list) {
        const info = await stat(filePath);
        if (!info.isFile()) throw new Error('Upload path is not a regular file: ' + filePath);
      }
      const element = await poll(async () => {
        const result = await this.page.inspect({ selectors: this.selectors, operation: 'fileInput', value: list.length }, {
          returnByValue: false, userGesture: false,
        });
        if (result.objectId) return result;
        this.#unique({ count: result.value });
        step.reason = 'element not found';
      }, timeout, () => 'Timed out waiting for ' + step.label + ': ' + step.reason, this.page.signal);
      try {
        await this.page.send('DOM.setFileInputFiles', { objectId: element.objectId, files: list });
      } finally {
        await this.page.releaseObjectSafe(element.objectId);
      }
    });
  }

  #check(checked, options) {
    return this.#step(checked ? 'check' : 'uncheck', async step => {
      const alreadyMatched = await this.#click('check', checked, options, step);
      if (alreadyMatched) return;
      if ((await this.#find('read', undefined, { ...options, readKey: 'checked' }, step)).checked !== checked) {
        throw new Error('Click did not change the checked state');
      }
    });
  }
  check(options) { return this.#check(true, options); }
  uncheck(options) { return this.#check(false, options); }
  #read(method, key, attribute, options) {
    return this.#step(method, async step => (await this.#find('read', attribute, { ...options, readKey: key }, step))[key]);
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
  async function read(probe, attribute, operation = 'read', readKey = undefined) {
    const result = await actual.inspect(operation, attribute, readKey ? { readKey } : undefined);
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
      toBeEmpty: state('toBeEmpty', () => read(result => result.empty, undefined, 'read', 'empty')),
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
        : read(result => matches(result.text, expected), undefined, 'read', 'text')),
      toContainText: web('toContainText', async expected => Array.isArray(expected)
        ? compareTexts(await actual.allTextContents(), expected, true)
        : read(result => matches(result.text, expected, true), undefined, 'read', 'text')),
      toHaveValue: web('toHaveValue', expected => read(result => result.value === undefined ? undefined : matchesExact(result.value, expected), undefined, 'read', 'value')),
      toHaveCount: web('toHaveCount', async expected => await actual.count() === expected),
      toHaveAttribute: (name, expected, { timeout } = {}) => retry('toHaveAttribute', name, timeout,
        () => read(({ attribute }) => attribute !== null && (expected === undefined || matchesExact(attribute, expected)), name, 'read', 'attribute')),
      toBeChecked: state('toBeChecked', () => read(result => result.checked, undefined, 'read', 'checked')),
      toBeDisabled: state('toBeDisabled', () => read(result => !result.enabled, undefined, 'read', 'enabled')),
      toBeEnabled: state('toBeEnabled', () => read(result => result.enabled, undefined, 'read', 'enabled')),
      toBeFocused: state('toBeFocused', () => read(result => result.focused, undefined, 'read', 'focused')),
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
