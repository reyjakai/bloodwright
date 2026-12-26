import assert from 'node:assert/strict';
import { setTimeout as delay } from 'node:timers/promises';
import { openBrowser } from './browser.mjs';
import { processChildren, sampleMemory } from './memory.mjs';
import { runWorkload } from './workloads.mjs';

/** @typedef {import('./browser.mjs').Configuration} Configuration */
/** @typedef {import('./workloads.mjs').Workload} Workload */
/** @typedef {import('./memory.mjs').Memory} Memory */
/** @typedef {{ configuration: Configuration, workload: Workload, origin: string }} Request */

/** @param {Request} request */
async function measure({ configuration, workload, origin }) {
  const start = performance.now();
  const session = await openBrowser(configuration);
  try {
    const startupMs = performance.now() - start;
    assert.equal(await session.page.evaluate('location.href'), 'about:blank');
    const children = await processChildren();
    const roots = children.get(process.pid) ?? [];
    assert.equal(roots.length, 1, 'Expected one browser root under the isolated Node client');
    const browser = await sampleMemory(roots[0], children);
    const startup = await sampleMemory(process.pid, children);
    assert(browser.processCount > 0 && startup.processCount > browser.processCount, 'Incomplete startup memory sample');
    let peak = startup;
    const controller = new AbortController();
    async function sample() {
      const memory = await sampleMemory(process.pid);
      if (memory.pssMiB > peak.pssMiB) peak = memory;
      return memory;
    }
    const sampling = workload === 'blank-tab' ? Promise.resolve() : (async () => {
      while (!controller.signal.aborted) {
        await delay(50, undefined, { signal: controller.signal }).catch(error => {
          if (!controller.signal.aborted) throw error;
        });
        if (!controller.signal.aborted) await sample();
      }
    })();
    // Observe sampling errors even while the browser workload is still running.
    void sampling.catch(() => {});
    try {
      const workStart = performance.now();
      if (workload !== 'blank-tab') await runWorkload(workload, session.page, origin);
      const durationMs = workload === 'blank-tab' ? startupMs : performance.now() - workStart;
      controller.abort();
      await sampling;
      const steady = workload === 'blank-tab' ? startup : await sample();
      return { version: session.version, durationMs, browser, startup, steady, peak };
    } finally {
      controller.abort();
      await sampling;
    }
  } finally {
    await session.close();
  }
}

/** @typedef {Awaited<ReturnType<typeof measure>>} Measurement */
/** @typedef {{ status: 'pass', measurement: Measurement } | { status: 'fail', error: string }} Response */

if (!process.send) throw new Error('Benchmark worker requires an IPC parent');
process.once('message', async (/** @type {Request} */ request) => {
  /** @type {Response} */
  let result;
  try {
    result = { status: 'pass', measurement: await measure(request) };
  } catch (error) {
    result = { status: 'fail', error: error instanceof Error ? error.message : String(error) };
  }
  process.send?.(result, () => process.disconnect?.());
});
