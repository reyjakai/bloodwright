import { fork } from 'node:child_process';
import { constants } from 'node:fs';
import { access, realpath, stat, writeFile } from 'node:fs/promises';
import { availableParallelism, release, totalmem } from 'node:os';
import { delimiter, resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { startFixtureServer } from '../evals/parity/fixture-server.mjs';
import { workloads } from './workloads.mjs';

/** @typedef {import('./browser.mjs').Configuration & { name: string }} Configuration */
/** @typedef {import('./worker.mjs').Request} Request */
/** @typedef {import('./worker.mjs').Response} Response */
/** @typedef {Response & { configuration: string, workload: Request['workload'], run: number }} Result */
/** @typedef {{ runs: number, smoke: boolean, configurations: Configuration[], skipped: string[], results: Result[], host: { node: string, kernel: string, cpus: number, ramMiB: number } }} Report */

const usage = 'Usage: node benchmarks/run.mjs [--runs <count>] [--smoke] [--json <path>] [--markdown <path>]';

/** @param {string} executable */
async function findExecutable(executable) {
  const candidates = executable.includes('/') ? [resolve(executable)]
    : (process.env.PATH ?? '').split(delimiter).filter(Boolean).map(dir => resolve(dir, executable));
  for (const candidate of candidates) {
    try {
      await access(candidate, constants.X_OK);
      if ((await stat(candidate)).isFile()) return await realpath(candidate);
    } catch (error) {
      if (!(error instanceof Error && 'code' in error &&
        ['ENOENT', 'ENOTDIR', 'EACCES'].includes(String(error.code)))) throw error;
    }
  }
}

/** @param {Request} request @returns {Promise<Response>} */
function runWorker(request) {
  return new Promise(resolve => {
    const worker = fork(new URL('./worker.mjs', import.meta.url), { execArgv: [] });
    /** @type {Response | undefined} */
    let response;
    worker.once('message', (/** @type {Response} */ value) => { response = value; });
    worker.once('error', error => { response = { status: 'fail', error: error.message }; });
    worker.once('close', (code, signal) => {
      resolve(code === 0 && response ? response : {
        status: 'fail',
        error: response?.status === 'fail' ? response.error : `Worker exited with ${signal ?? code}`,
      });
    });
    worker.send(request, error => {
      if (error) response = { status: 'fail', error: error.message };
    });
  });
}

/** @param {number[]} values */
function median(values) {
  if (values.length === 0) return '—';
  values.sort((a, b) => a - b);
  const middle = Math.floor(values.length / 2);
  return ((values[middle] + values[Math.floor((values.length - 1) / 2)]) / 2).toFixed(1);
}

/** @param {Report} report */
function markdown(report) {
  const lines = [
    '# Bloodwright benchmark',
    '',
    '| Configuration | CDP version | Workload | Passed | Failed | Median ms | Browser startup PSS MiB | Total startup PSS MiB | Total peak PSS MiB | Total steady PSS MiB | Total peak RSS MiB | Total peak private MiB | Total peak committed MiB |',
    '| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |',
  ];
  for (const { name } of report.configurations) {
    for (const workload of workloads) {
      const rows = report.results.filter(result => result.configuration === name && result.workload === workload);
      const measurements = rows.flatMap(result => result.status === 'pass' ? [result.measurement] : []);
      const versions = [...new Set(measurements.map(data => data.version))].join(', ') || '—';
      const metrics = [
        measurements.map(data => data.durationMs),
        measurements.map(data => data.browser.pssMiB),
        measurements.map(data => data.startup.pssMiB),
        measurements.map(data => data.peak.pssMiB),
        measurements.map(data => data.steady.pssMiB),
        measurements.map(data => data.peak.rssMiB),
        measurements.map(data => data.peak.privateMiB),
        measurements.map(data => data.peak.committedMiB),
      ];
      lines.push(`| ${[name, versions, workload, measurements.length, rows.length - measurements.length, ...metrics.map(median)].join(' | ')} |`);
    }
  }
  if (report.skipped.length) lines.push('', ...report.skipped.map(reason => `Skipped: ${reason}`));
  return lines.join('\n') + '\n';
}

async function main() {
  const { values } = parseArgs({ options: {
    runs: { type: 'string', default: '3' },
    smoke: { type: 'boolean', default: false },
    json: { type: 'string' },
    markdown: { type: 'string' },
    help: { type: 'boolean' },
  } });
  if (values.help) {
    console.log(usage);
    return;
  }
  const requestedRuns = Number(values.runs);
  if (!/^\d+$/.test(values.runs) || !Number.isSafeInteger(requestedRuns) || requestedRuns < 1) {
    throw new Error('--runs must be a positive integer');
  }
  if (process.platform !== 'linux') throw new Error('This benchmark requires Linux /proc');
  const chromium = await findExecutable(process.env.BLOODWRIGHT_BENCH_CHROME ?? 'google-chrome');
  if (!chromium) throw new Error('Chrome executable not found; set BLOODWRIGHT_BENCH_CHROME');
  /** @type {Configuration[]} */
  const configurations = [
    { name: 'playwright-chromium', engine: 'chromium', driver: 'stock', executablePath: chromium },
    { name: 'bloodwright-chromium-pw', engine: 'chromium', driver: 'adapter', executablePath: chromium },
    { name: 'bloodwright-chromium-direct', engine: 'chromium', driver: 'direct', executablePath: chromium },
  ];
  const runs = values.smoke ? 1 : requestedRuns;
  /** @type {Report} */
  const report = {
    runs, smoke: values.smoke, configurations, skipped: [], results: [],
    host: { node: process.version, kernel: release(), cpus: availableParallelism(), ramMiB: totalmem() / 1024 ** 2 },
  };
  if (!values.smoke) {
    const blood = await findExecutable(process.env.BLOODWRIGHT_BENCH_BLOOD ?? 'blood-browser');
    if (blood) {
      configurations.push(
        { name: 'bloodwright-blood-pw', engine: 'blood', driver: 'adapter', executablePath: blood },
        { name: 'bloodwright-blood-direct', engine: 'blood', driver: 'direct', executablePath: blood },
      );
    } else {
      report.skipped.push('bloodwright-blood-pw and bloodwright-blood-direct (Blood Browser not found)');
    }
  }

  const fixture = await startFixtureServer();
  try {
    for (let run = 1; run <= runs; run++) {
      const ordered = run % 2 ? configurations : [...configurations].reverse();
      for (const workload of workloads) {
        for (const configuration of ordered) {
          const response = await runWorker({ configuration, workload, origin: fixture.origin });
          report.results.push({ ...response, configuration: configuration.name, workload, run });
          if (response.status === 'fail') {
            console.error(`${configuration.name} / ${workload} / run ${run}: ${response.error}`);
            process.exitCode = 1;
          }
        }
      }
    }
  } finally {
    await fixture.close();
  }
  const table = markdown(report);
  process.stdout.write(table);
  if (values.json) await writeFile(values.json, JSON.stringify(report, null, 2) + '\n');
  if (values.markdown) await writeFile(values.markdown, table);
}

main().catch(error => {
  console.error(error instanceof Error ? error.message : String(error));
  console.error(usage);
  process.exitCode = 2;
});
