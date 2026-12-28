import { spawn } from 'node:child_process';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { availableParallelism, release, totalmem } from 'node:os';
import { join } from 'node:path';
import { parseArgs } from 'node:util';
import { processChildren } from './memory.mjs';

/** @typedef {{ name: string, command: string }} Configuration */
/** @typedef {{ passed: number, failed: number, flaky: number, skipped: number, didNotRun: number, interrupted: number, timeouts: number }} Counts */
/** @typedef {{ configuration: string, run: number, exitCode: number | null, elapsedSeconds: number, peakBrowserPssMiB: number, peakTreePssMiB: number, counts: Counts }} Result */

const usage = 'Usage: node benchmarks/suite.mjs --config <name>=<shell command> [--config ...] [--runs <count>] [--cwd <dir>] [--json <path>] [--markdown <path>] [--logs <dir>]';
const browserNames = /^(chrome|chromium|headless_shell|chrome_crashpad|blood-browser|msedge|brave)/;

/** @param {number} pid */
async function pssKiB(pid) {
  try {
    const match = /^Pss:\s+(\d+) kB$/m.exec(await readFile(`/proc/${pid}/smaps_rollup`, 'utf8'));
    return match ? Number(match[1]) : 0;
  } catch { return 0; }
}

/** @param {number} pid */
async function comm(pid) {
  try { return (await readFile(`/proc/${pid}/comm`, 'utf8')).trim(); } catch { return ''; }
}

/** Sums PSS over the command's process tree, and over the browser processes in it. @param {number} rootPid */
async function sampleTree(rootPid) {
  const children = await processChildren();
  const pids = new Set([rootPid]);
  for (const pid of pids) for (const child of children.get(pid) ?? []) pids.add(child);
  let tree = 0;
  let browser = 0;
  await Promise.all([...pids].map(async pid => {
    const kib = await pssKiB(pid);
    tree += kib;
    if (browserNames.test(await comm(pid))) browser += kib;
  }));
  return { tree: tree / 1024, browser: browser / 1024 };
}

/** Reads Playwright's list/line reporter summary. @param {string} output @returns {Counts} */
export function parseSummary(output) {
  // eslint-disable-next-line no-control-regex
  const text = output.replace(/\x1b\[[0-9;]*m/g, '');
  /** @param {string} label */
  const count = label => Number(new RegExp(`^\\s+(\\d+) ${label}\\b`, 'm').exec(text)?.[1] ?? 0);
  return {
    passed: count('passed'), failed: count('failed'), flaky: count('flaky'), skipped: count('skipped'),
    didNotRun: count('did not run'), interrupted: count('interrupted'),
    timeouts: text.match(/^\s+Test timeout of \d+ms exceeded/gm)?.length ?? 0,
  };
}

/** @param {Configuration} configuration @param {number} run @param {string} cwd @param {string} [logs] @returns {Promise<Result>} */
async function runOnce(configuration, run, cwd, logs) {
  const started = performance.now();
  // A process group lets us stop dev servers the suite leaves behind; wait for `exit`, since
  // they can hold the output pipes open.
  const child = spawn('bash', ['-c', configuration.command], { cwd, detached: true, stdio: ['ignore', 'pipe', 'pipe'] });
  // Detached, so Ctrl+C would not reach the suite on its own.
  const interrupt = () => {
    try { process.kill(-(/** @type {number} */ (child.pid)), 'SIGKILL'); } catch { /* group already gone */ }
    process.exit(130);
  };
  process.once('SIGINT', interrupt).once('SIGTERM', interrupt);
  let output = '';
  child.stdout.on('data', data => { output += data; });
  child.stderr.on('data', data => { output += data; });
  let peakTree = 0;
  let peakBrowser = 0;
  let sampling = true;
  const sampler = (async () => {
    while (sampling) {
      const { tree, browser } = await sampleTree(/** @type {number} */ (child.pid));
      peakTree = Math.max(peakTree, tree);
      peakBrowser = Math.max(peakBrowser, browser);
      await new Promise(resolve => setTimeout(resolve, 250));
    }
  })();
  /** @type {number | null} */
  const exitCode = await new Promise(resolve => child.once('exit', code => resolve(code)));
  const elapsedSeconds = (performance.now() - started) / 1000;
  process.off('SIGINT', interrupt).off('SIGTERM', interrupt);
  sampling = false;
  await sampler;
  try { process.kill(-(/** @type {number} */ (child.pid)), 'SIGKILL'); } catch { /* group already gone */ }
  if (logs) await writeFile(join(logs, `${configuration.name}-${run}.log`), output);
  return {
    configuration: configuration.name, run, exitCode, elapsedSeconds,
    peakBrowserPssMiB: peakBrowser, peakTreePssMiB: peakTree, counts: parseSummary(output),
  };
}

/** @param {number[]} values */
function median(values) {
  const sorted = [...values].sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  return (sorted[middle] + sorted[Math.floor((sorted.length - 1) / 2)]) / 2;
}

/** @param {Result[]} results @param {Configuration[]} configurations */
export function markdown(results, configurations) {
  const rows = configurations.map(({ name }) => {
    const mine = results.filter(result => result.configuration === name);
    const counts = mine.map(result => `${result.counts.passed}/${result.counts.failed}/${result.counts.flaky}/${result.counts.timeouts}`);
    return `| ${name} | ${mine.length} | ${median(mine.map(r => r.elapsedSeconds)).toFixed(1)} `
      + `(${Math.min(...mine.map(r => r.elapsedSeconds)).toFixed(0)}–${Math.max(...mine.map(r => r.elapsedSeconds)).toFixed(0)}) `
      + `| ${median(mine.map(r => r.peakBrowserPssMiB)).toFixed(0)} | ${counts.join(', ')} |`;
  });
  return [
    '| Configuration | Runs | Median seconds (range) | Median peak browser PSS MiB | Passed/failed/flaky/timeouts per run |',
    '| --- | ---: | ---: | ---: | --- |',
    ...rows,
  ].join('\n') + '\n';
}

async function main() {
  const { values } = parseArgs({
    options: {
      config: { type: 'string', multiple: true }, runs: { type: 'string', default: '5' },
      cwd: { type: 'string', default: process.cwd() }, json: { type: 'string' }, markdown: { type: 'string' },
      logs: { type: 'string' },
    },
  });
  const runs = Number(values.runs);
  /** @type {Configuration[]} */
  const configurations = (values.config ?? []).map(spec => {
    const split = spec.indexOf('=');
    return { name: spec.slice(0, split), command: spec.slice(split + 1) };
  });
  if (process.platform !== 'linux' || !Number.isInteger(runs) || runs < 1 || configurations.length === 0
    || configurations.some(({ name, command }) => !name || !command)) {
    console.error(usage);
    process.exit(2);
  }
  if (values.logs) await mkdir(values.logs, { recursive: true });
  /** @type {Result[]} */
  const results = [];
  for (let run = 1; run <= runs; run++) {
    // Alternate the order so warm caches and host drift don't favor one configuration.
    const order = run % 2 ? configurations : [...configurations].reverse();
    for (const configuration of order) {
      const result = await runOnce(configuration, run, values.cwd, values.logs);
      results.push(result);
      console.error(JSON.stringify(result));
    }
  }
  const report = {
    host: { node: process.version, kernel: release(), cpus: availableParallelism(), ramMiB: Math.round(totalmem() / 2 ** 20) },
    runs, configurations, results,
  };
  if (values.json) await writeFile(values.json, JSON.stringify(report, null, 2) + '\n');
  const table = markdown(results, configurations);
  if (values.markdown) await writeFile(values.markdown, table);
  process.stdout.write(table);
  if (results.some(result => result.exitCode !== 0)) process.exitCode = 1;
}

if (import.meta.url === `file://${process.argv[1]}`) await main();
