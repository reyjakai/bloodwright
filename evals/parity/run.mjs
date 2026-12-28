import { writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { chromium } from '../../packages/bloodwright/index.js';
import { categories } from './cases.mjs';
import { startFixtureServer } from './fixture-server.mjs';

/** @typedef {import('../../packages/bloodwright/index.js').Browser} Browser */
/** @typedef {import('./cases.mjs').ParityCase} ParityCase */
/** @typedef {'chromium' | 'blood'} Engine */
/** @typedef {{ category: string, name: string, durationMs: number } & ({ status: 'pass' } | { status: 'fail', error: string })} Result */
/** @typedef {{ engine: Engine, browserVersion: string, results: Result[] }} Report */

const usage = 'Usage: node evals/parity/run.mjs --engine chromium|blood [--strict] [--json <path>] [--markdown <path>]';

/** @param {unknown} error */
function errorMessage(error) {
  return error instanceof Error ? error.message : String(error);
}

/** @param {() => Promise<void>} run */
async function withCaseDeadline(run) {
  /** @type {NodeJS.Timeout | undefined} */
  let timeout;
  try {
    await Promise.race([
      run(),
      new Promise((_, reject) => {
        timeout = setTimeout(() => reject(new Error('Case exceeded 10 seconds')), 10_000);
      }),
    ]);
  } finally {
    clearTimeout(timeout);
  }
}

/** @param {Browser} browser @param {ParityCase} test @param {string} category @param {string} origin @returns {Promise<Result>} */
async function runCase(browser, test, category, origin) {
  const start = performance.now();
  const result = () => ({ category, name: test.name, durationMs: Math.round(performance.now() - start) });
  try {
    const context = await browser.newContext({ viewport: { width: 800, height: 600 }, deviceScaleFactor: 1 });
    try {
      context.setDefaultTimeout(3_000);
      context.setDefaultNavigationTimeout(3_000);
      await withCaseDeadline(async () => test.run({ browser, page: await context.newPage(), origin }));
    } finally {
      await context.close();
    }
    return { ...result(), status: 'pass' };
  } catch (error) {
    return { ...result(), status: 'fail', error: errorMessage(error) };
  }
}

/** @param {Engine} engine @returns {Promise<Report>} */
async function evaluate(engine) {
  const fixtures = await startFixtureServer();
  try {
    const browser = await chromium.launch({ engine, timeout: 30_000 });
    try {
      /** @type {Result[]} */
      const results = [];
      for (const category of categories) {
        for (const test of category.cases) {
          results.push(await runCase(browser, test, category.name, fixtures.origin));
        }
      }
      return { engine, browserVersion: browser.version(), results };
    } finally {
      await browser.close();
    }
  } finally {
    await fixtures.close();
  }
}

/** @param {Report} report */
function markdownReport({ engine, browserVersion, results }) {
  const rows = categories.map(({ name }) => {
    const cases = results.filter(result => result.category === name);
    const passed = cases.filter(result => result.status === 'pass').length;
    return '| ' + name + ' | ' + passed + ' | ' + (cases.length - passed) + ' |';
  });
  const failures = results.filter(result => result.status === 'fail');
  const lines = [
    '# Playwright parity: ' + engine,
    '',
    'Browser version reported by CDP: ' + browserVersion,
    '',
    '| Category | Passed | Failed |',
    '| --- | ---: | ---: |',
    ...rows,
    '| **Total** | **' + (results.length - failures.length) + '** | **' + failures.length + '** |',
  ];
  if (failures.length) {
    lines.push('', '## Failures', '');
    for (const { name, error } of failures) {
      const summary = error.replace(/\s+/g, ' ').trim().slice(0, 240);
      lines.push('- ' + name + ': ' + summary);
    }
  }
  return lines.join('\n') + '\n';
}

async function main() {
  const { values } = parseArgs({
    options: {
      engine: { type: 'string' },
      strict: { type: 'boolean' },
      json: { type: 'string' },
      markdown: { type: 'string' },
      help: { type: 'boolean' },
    },
  });
  if (values.help) {
    process.stdout.write(usage + '\n');
    return;
  }
  const { engine, json, markdown, strict } = values;
  if (engine !== 'chromium' && engine !== 'blood') throw new Error('Choose --engine chromium or --engine blood.');
  if (json === '' || markdown === '') throw new Error('Report paths must not be empty.');
  if (json && markdown && resolve(json) === resolve(markdown)) throw new Error('Report paths must be different.');

  const report = await evaluate(engine);
  const scorecard = markdownReport(report);
  if (json) await writeFile(json, JSON.stringify(report, null, 2) + '\n');
  if (markdown) await writeFile(markdown, scorecard);
  process.stdout.write(scorecard);
  if (strict && report.results.some(result => result.status === 'fail')) process.exitCode = 1;
}

try {
  await main();
} catch (error) {
  process.stderr.write(errorMessage(error) + '\n' + usage + '\n');
  process.exitCode = 2;
}
