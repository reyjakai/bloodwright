import { randomUUID } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { launchDirectSession } from './direct-session.js';
import { launchTrackedChromium, withBloodwright } from './launch.js';
import { discoverBrowser, operationTimeout } from './launcher.js';
import { loadPeer } from './playwright-peer.js';
import { diffSnapshots, formatAriaTree, parseRef } from './snapshot.js';

const selectionOptions = ['engine', 'executablePath', 'cdpUrl', 'headless'];

async function pageInfo(page, tabIndex) {
  const title = await page.title();
  return { url: page.url(), title, tabIndex };
}

function interrupt(result, signal, onAbort) {
  if (!signal) return result;
  return new Promise((resolve, reject) => {
    const abort = () => {
      onAbort();
      reject(signal.reason);
    };
    signal.addEventListener('abort', abort, { once: true });
    const settle = callback => value => {
      signal.removeEventListener('abort', abort);
      callback(value);
    };
    result.then(settle(resolve), settle(reject));
  });
}

class BrowserSession {
  snapshots = new WeakMap();
  lifetime = new AbortController();
  activePage;

  constructor(context, launchOptions, close) {
    this.context = context;
    this.launchOptions = { ...launchOptions, engine: launchOptions.engine ?? 'auto', headless: launchOptions.headless ?? true };
    this.close = close;
  }

  page() {
    const page = this.activePage;
    return page && !page.isClosed() ? page : this.activePage = this.context.pages()[0];
  }

  state(page) {
    if (!this.snapshots.has(page)) {
      const state = { cdp: undefined, lastSnapshotLines: undefined, lastSnapshotInteractive: false, refs: new Map() };
      this.snapshots.set(page, state);
      page.on('framenavigated', (frame) => {
        if (frame !== page.mainFrame()) return;
        state.lastSnapshotLines = undefined;
        state.refs.clear();
      });
    }
    return this.snapshots.get(page);
  }

  async cdp(page) {
    const state = this.state(page);
    return state.cdp ??= await this.context.newCDPSession(page);
  }

  async info(page) {
    return pageInfo(page, this.context.pages().indexOf(page));
  }
}

export class SessionManager {
  #sessions = new Map();
  #operations = new Map();
  #cleanups = new Set();
  #profileDir;

  constructor({ profileDir } = {}) {
    this.#profileDir = profileDir;
  }

  #trackCleanup(cleanup) {
    this.#cleanups.add(cleanup);
    const remove = () => this.#cleanups.delete(cleanup);
    void cleanup.then(remove, remove);
  }

  #retire(name) {
    const current = this.#sessions.get(name);
    if (current) {
      this.#sessions.delete(name);
      current.lifetime.abort();
      return current.close();
    }
  }

  #run(name, operation, signal, cooperative = false) {
    if (signal?.aborted) return Promise.reject(signal.reason);
    let queue = this.#operations.get(name);
    if (!queue) {
      queue = { pending: Promise.resolve(), opening: undefined, closed: false };
      this.#operations.set(name, queue);
    }
    let running = false;
    const previous = queue.pending;
    const result = previous.then(async () => {
      signal?.throwIfAborted();
      if (queue.closed) throw new Error('Session closed: ' + name);
      running = true;
      try {
        return await operation(queue);
      } finally {
        running = false;
      }
    });
    const response = interrupt(result, signal, () => {
      if (!running || cooperative || this.#operations.get(name) !== queue) return;
      const closing = this.#retire(name);
      if (closing) this.#trackCleanup(closing);
      if (queue.opening) this.#trackCleanup(queue.opening.catch(() => {}));
    });
    const pending = previous.then(() => response).catch(() => {}).finally(() => {
      if (this.#operations.get(name) === queue && queue.pending === pending) this.#operations.delete(name);
    });
    queue.pending = pending;
    return response;
  }

  #get(name) {
    const session = this.#sessions.get(name);
    if (!session) throw new Error('No open session: ' + name);
    return session;
  }

  #withPage(name, operation, signal, cooperative) {
    return this.#run(name, () => {
      const session = this.#get(name);
      const page = session.page();
      if (!page) throw new Error('No open tab in session: ' + name);
      return operation(session, page);
    }, signal, cooperative);
  }

  async #launchBrowser(options) {
    const playwright = loadPeer('playwright', { optional: true });
    if (!playwright) return { browser: await launchDirectSession(options) };
    if (options.cdpUrl === undefined) {
      const { executablePath, engine } = await discoverBrowser(options);
      if (engine === 'blood') {
        return { browser: await launchDirectSession({ ...options, executablePath, engine }) };
      }
      if (this.#profileDir && engine === 'chromium') {
        const { context, remove } = await launchTrackedChromium(playwright.chromium, executablePath, options, this.#profileDir);
        return { browser: context.browser(), context, remove };
      }
    }
    return { browser: await withBloodwright(playwright.chromium).launch(options) };
  }

  async #launch(session, queue, previous, options, signal) {
    if (previous) {
      await this.#retire(session);
    }
    signal?.throwIfAborted();
    if (queue.closed) throw new Error('Session closed: ' + session);

    const { browser, context: trackedContext, remove } = await this.#launchBrowser(options);
    let closing;
    const close = () => closing ??= (async () => {
      await browser.close();
      await remove?.();
    })();
    try {
      signal?.throwIfAborted();
      if (queue.closed) throw new Error('Session closed: ' + session);
      const isExternalCdp = options.cdpUrl !== undefined;
      const context = trackedContext ?? (isExternalCdp
        ? (typeof browser.defaultContext === 'function'
          ? await browser.defaultContext()
          : (browser.contexts?.()[0] ?? await browser.newContext()))
        : await browser.newContext());
      signal?.throwIfAborted();
      if (queue.closed) throw new Error('Session closed: ' + session);
      const current = new BrowserSession(context, options, close);
      if (isExternalCdp) {
        const existing = context.pages();
        const blank = existing.find(p => {
          const u = p.url?.() ?? '';
          return u === '' || u === 'about:blank' || u === 'chrome://newtab/' || u === 'edge://newtab/';
        });
        current.activePage = blank ?? await context.newPage();
      }
      this.#sessions.set(session, current);
      browser.once('disconnected', () => {
        current.lifetime.abort();
        if (this.#sessions.get(session) === current) this.#sessions.delete(session);
        if (remove) this.#trackCleanup(close());
      });
      return current;
    } catch (error) {
      await close();
      throw error;
    }
  }

  open({ session = 'default', url, engine, executablePath, cdpUrl, headless, lowMemory, timeout, waitUntil, signal }) {
    const resolvedCdpUrl = cdpUrl ?? (process.env.BLOODWRIGHT_CDP_URL || undefined);
    const options = { engine, executablePath, cdpUrl: resolvedCdpUrl, headless, lowMemory, timeout };
    return this.#run(session, async (queue) => {
      let current = this.#sessions.get(session);
      if (!current || selectionOptions.some(key => options[key] !== undefined && options[key] !== current.launchOptions[key])) {
        const opening = queue.opening = this.#launch(session, queue, current, options, signal);
        try {
          current = await opening;
        } finally {
          if (queue.opening === opening) queue.opening = undefined;
        }
      }
      signal?.throwIfAborted();
      const page = current.page() ?? (current.activePage = await current.context.newPage());
      const state = current.state(page);
      state.lastSnapshotLines = undefined;
      state.lastSnapshotInteractive = false;
      state.refs.clear();
      await page.goto(url, { timeout, waitUntil });
      return { session, ...await current.info(page) };
    }, signal);
  }

  snapshot({ session = 'default', diff = false, interactive, signal } = {}) {
    return this.#withPage(session, async (current, page) => {
      const state = current.state(page);
      const effInteractive = interactive !== undefined
        ? Boolean(interactive)
        : (diff ? state.lastSnapshotInteractive : false);
      const cdp = await current.cdp(page);
      const [{ nodes }, frameTreeResp] = await Promise.all([
        cdp.send('Accessibility.getFullAXTree'),
        cdp.send('Page.getFrameTree').catch(() => null),
      ]);
      const snapshot = formatAriaTree(nodes, { interactive: effInteractive });
      const childFrameIds = [];
      const walkFrames = (node, rootId) => {
        if (!node || childFrameIds.length >= 16) return;
        const fid = node.frame?.id;
        if (fid && fid !== rootId) childFrameIds.push(fid);
        for (const child of node.childFrames ?? []) walkFrames(child, rootId);
      };
      if (frameTreeResp?.frameTree) {
        walkFrames(frameTreeResp.frameTree, frameTreeResp.frameTree.frame?.id);
      }
      if (childFrameIds.length > 0) {
        const subTrees = await Promise.all(
          childFrameIds.map(frameId => cdp.send('Accessibility.getFullAXTree', { frameId }).catch(() => null)),
        );
        for (const subTree of subTrees) {
          if (!subTree?.nodes?.length) continue;
          const sub = formatAriaTree(subTree.nodes, {
            interactive: effInteractive,
            baseDepth: effInteractive ? 0 : 1,
            refStart: snapshot.refs.size + 1,
          });
          if (sub.lines.length > 0) {
            snapshot.lines.push(...sub.lines);
            for (const [k, v] of sub.refs) snapshot.refs.set(k, v);
          }
        }
        snapshot.text = snapshot.lines.join('\n');
      }
      const isDiff = diff && state.lastSnapshotLines !== undefined;
      const { text, changed } = isDiff
        ? diffSnapshots(state.lastSnapshotLines, snapshot.lines)
        : { text: snapshot.text, changed: true };
      state.lastSnapshotLines = snapshot.lines;
      state.lastSnapshotInteractive = effInteractive;
      state.refs = snapshot.refs;
      const rootNode = nodes.find(n => n.role?.value === 'RootWebArea');
      const title = rootNode?.name?.value ?? await page.title();
      const url = page.url();
      return { session, url, title, text, isDiff, changed, interactive: effInteractive, refsCount: snapshot.refs.size };
    }, signal);
  }

  currentUrl(session = 'default') {
    return this.#sessions.get(session)?.page()?.url();
  }

  #target(name, target, operation, signal) {
    return this.#withPage(name, async (session, page) => {
      const ref = parseRef(target);
      if (!ref) return operation(page.locator(target), false);
      const entry = session.state(page).refs.get(ref);
      if (!entry) throw new Error('Unknown ref: ' + ref + '; take a snapshot first');
      if (page.withRef) return page.withRef(entry.backendDOMNodeId, operation);
      const cdp = await session.cdp(page);
      const slot = 'bloodwright:' + randomUUID();
      let handle;
      try {
        const { object } = await cdp.send('DOM.resolveNode', {
          backendNodeId: entry.backendDOMNodeId, objectGroup: slot,
        });
        await cdp.send('Runtime.callFunctionOn', {
          objectId: object.objectId,
          functionDeclaration: 'function (slot) { globalThis[slot] = this; }',
          arguments: [{ value: slot }],
        });
        handle = await page.evaluateHandle((key) => {
          const node = globalThis[key];
          delete globalThis[key];
          return node;
        }, slot);
        const element = handle.asElement();
        if (!element) throw new Error('Ref is no longer available: ' + ref);
        return await operation(element, true);
      } finally {
        await handle?.dispose().catch(() => {});
        await cdp.send('Runtime.releaseObjectGroup', { objectGroup: slot }).catch(() => {});
      }
    }, signal);
  }

  click({ session = 'default', target, timeout, signal }) {
    return this.#target(session, target, element => element.click({ timeout }), signal);
  }

  fill({ session = 'default', target, value, timeout, signal }) {
    return this.#target(session, target, element => element.fill(value, { timeout }), signal);
  }

  type({ session = 'default', target, text, timeout, signal }) {
    return this.#target(session, target, (element, isRef) => {
      if (!isRef) return element.pressSequentially(text, { timeout });
      return element.type(text, { timeout });
    }, signal);
  }

  press({ session = 'default', target, key, timeout, signal }) {
    if (!target) return this.#withPage(session, (_, page) => page.keyboard.press(key), signal);
    return this.#target(session, target, element => element.press(key, { timeout }), signal);
  }

  hover({ session = 'default', target, timeout, signal }) {
    return this.#target(session, target, element => element.hover({ timeout }), signal);
  }

  select({ session = 'default', target, value, timeout, signal }) {
    return this.#target(session, target, element => element.selectOption(value, { timeout }), signal);
  }

  text({ session = 'default', target = 'body', timeout, signal } = {}) {
    return this.#target(session, target, async element => ({ text: await element.innerText({ timeout }) }), signal);
  }

  eval({ session = 'default', expression, signal }) {
    return this.#withPage(session, async (_, page) => ({ value: await page.evaluate(expression) }), signal);
  }

  screenshot({ session = 'default', path, fullPage = false, timeout, signal } = {}) {
    return this.#withPage(session, async (_, page) => {
      const png = await page.screenshot({ path, fullPage, timeout, type: 'png' });
      return path === undefined ? { base64: png.toString('base64') } : { path };
    }, signal);
  }

  #navigate(session, method, timeout, signal) {
    return this.#withPage(session, async (current, page) => {
      await page[method]({ timeout });
      return { session, ...await current.info(page) };
    }, signal);
  }

  back({ session = 'default', timeout, signal } = {}) {
    return this.#navigate(session, 'goBack', timeout, signal);
  }

  forward({ session = 'default', timeout, signal } = {}) {
    return this.#navigate(session, 'goForward', timeout, signal);
  }

  reload({ session = 'default', timeout, signal } = {}) {
    return this.#navigate(session, 'reload', timeout, signal);
  }

  tabs({ session = 'default', signal } = {}) {
    return this.#run(session, async () => {
      const current = this.#get(session);
      const active = current.page();
      const tabs = await Promise.all(current.context.pages().map(async (page, index) => ({
        ...await pageInfo(page, index), active: page === active,
      })));
      return { session, tabs };
    }, signal);
  }

  newTab({ session = 'default', url, timeout, signal } = {}) {
    return this.#run(session, async () => {
      const current = this.#get(session);
      const page = current.activePage = await current.context.newPage();
      if (url !== undefined) await page.goto(url, { timeout });
      return { session, ...await current.info(page) };
    }, signal);
  }

  switchTab({ session = 'default', index, signal }) {
    return this.#run(session, async () => {
      const current = this.#get(session);
      const page = current.context.pages()[index];
      if (!page) throw new Error('No tab at index: ' + index);
      await page.bringToFront();
      current.activePage = page;
      return { session, ...await current.info(page) };
    }, signal);
  }

  closeTab({ session = 'default', index, signal } = {}) {
    return this.#run(session, async () => {
      const current = this.#get(session);
      const pages = current.context.pages();
      const tabIndex = index ?? pages.indexOf(current.page());
      const page = pages[tabIndex];
      if (!page) throw new Error('No tab at index: ' + tabIndex);
      await page.close();
      return { session, tabIndex };
    }, signal);
  }

  wait({ session = 'default', target, timeout, signal }) {
    const milliseconds = typeof target === 'number' || /^\d+$/.test(target) ? Number(target) : undefined;
    if (milliseconds !== undefined) {
      return this.#withPage(session, async (current) => {
        const lifetime = current.lifetime.signal;
        await delay(operationTimeout(milliseconds), undefined, {
          signal: signal ? AbortSignal.any([signal, lifetime]) : lifetime,
        });
      }, signal, true);
    }
    return this.#target(session, target, (element, isRef) => isRef
      ? element.waitForElementState('visible', { timeout }) : element.waitFor({ state: 'visible', timeout }), signal);
  }

  listSessions() {
    return [...this.#sessions.keys()];
  }

  status({ session = 'default', signal } = {}) {
    return this.#run(session, async () => {
      const current = this.#sessions.get(session);
      const page = current?.page();
      return {
        session, open: Boolean(current), tabs: current?.context.pages().length ?? 0,
        ...(page ? await current.info(page) : { url: null, title: null, tabIndex: null }),
      };
    }, signal);
  }

  async close({ session = 'default', signal } = {}) {
    signal?.throwIfAborted();
    const queue = this.#operations.get(session);
    if (queue) {
      queue.closed = true;
      this.#operations.delete(session);
    }
    const closing = this.#retire(session);
    if (closing) {
      this.#trackCleanup(closing);
      await closing;
    }
    await queue?.opening?.catch(() => {});
    return { session, closed: Boolean(closing) };
  }

  async closeAll() {
    const names = new Set([...this.#sessions.keys(), ...this.#operations.keys()]);
    const results = await Promise.allSettled([...names].map(session => this.close({ session })));
    results.push(...await Promise.allSettled(this.#cleanups));
    const failure = results.find(result => result.status === 'rejected');
    if (failure) throw failure.reason;
  }
}
