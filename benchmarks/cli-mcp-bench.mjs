import assert from 'node:assert/strict';
import { execFile, execFileSync, spawn } from 'node:child_process';
import { mkdtemp, readFile, readlink, realpath, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { availableParallelism, cpus, release, totalmem } from 'node:os';
import { basename, join, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { parseArgs, promisify } from 'node:util';
import { fixturePage, fixtures } from './cli-mcp-fixtures.mjs';
import { processChildren, sampleMemory } from './memory.mjs';

/** @typedef {import('./cli-mcp-fixtures.mjs').Fixture} Fixture */
/** @typedef {{ capabilities?: { tools?: object }, isError?: boolean, content?: { type: string, text: string }[] }} McpResult */
/** @typedef {{ id?: number, error?: unknown, result?: McpResult }} RpcResponse */
/** @typedef {{ env: NodeJS.ProcessEnv, dir: string, deps: string, chrome: string }} ToolOptions */
/** @typedef {{
 *   start: () => void | Promise<void>,
 *   open: (url: string) => Promise<string[]>,
 *   snapshot: (first: boolean) => Promise<string[]>,
 *   fill: (target: string, value: string) => Promise<string[]>,
 *   click: (target: string) => Promise<string[]>,
 *   close: () => Promise<void>,
 * }} BrowserTool */
/** @typedef {{ supervisor: number, chrome: string, deps: string, countTokens: (text: string) => number }} TrialContext */
/** @typedef {Awaited<ReturnType<typeof executeTrial>> & { run: number }} Trial */

const file = fileURLToPath(import.meta.url);
const root = fileURLToPath(new URL('../', import.meta.url));
const cli = join(root, 'packages/bloodwright/cli.js');
const arms = ['bloodwright-cli', 'bloodwright-mcp', 'agent-browser', 'playwright-mcp'];
const run = promisify(execFile);
const timeout = 30_000;
const interval = 20;
const mib = 1024 ** 2;
const { values: options } = parseArgs({
  options: {
    smoke: { type: 'boolean' },
    deps: { type: 'string', default: '/tmp/bw-bench-deps' },
    chrome: { type: 'string', default: '/opt/.devin/chrome/chrome/linux-156.0.8078.47/chrome-linux64/chrome' },
    output: { type: 'string' },
  },
});

// Adopt and reap detached daemons, Chrome helpers, and anything else that reparents.
const subreaper = `
import ctypes, os, subprocess, sys
libc = ctypes.CDLL(None, use_errno=True)
if libc.prctl(36, 1, 0, 0, 0):
    raise OSError(ctypes.get_errno(), "PR_SET_CHILD_SUBREAPER")
worker = subprocess.Popen(sys.argv[1:], env={**os.environ, "BW_SUBREAPER": str(os.getpid())})
while True:
    pid, status = os.waitpid(-1, 0)
    if pid == worker.pid:
        sys.exit(os.waitstatus_to_exitcode(status))
`;

/** @param {string} command @param {string[]} args @param {NodeJS.ProcessEnv} env */
function createMcp(command, args, env) {
  const child = spawn(command, args, { env, stdio: ['pipe', 'pipe', 'pipe'] });
  let id = 0;
  /** @type {(PromiseWithResolvers<McpResult> & { id: number }) | undefined} */
  let pending;
  /** @type {unknown} */
  let failure;
  let stderr = '';
  child.stderr.setEncoding('utf8').on('data', data => { stderr = (stderr + data).slice(-8192); });
  const exited = new Promise(resolve => child.once('close', resolve));
  /** @param {unknown} error */
  const fail = error => {
    failure ??= error;
    pending?.reject(failure);
  };
  child.on('error', fail);
  child.stdin.on('error', fail);
  child.once('exit', (code, signal) => fail(new Error(`MCP exited (${code ?? signal}): ${stderr}`)));
  createInterface({ input: child.stdout }).on('line', line => {
    try {
      /** @type {RpcResponse} */
      const message = JSON.parse(line);
      if (!pending || message.id !== pending.id) return;
      if (message.error) pending.reject(new Error(JSON.stringify(message.error)));
      else {
        assert(message.result, 'Missing MCP result');
        pending.resolve(message.result);
      }
    } catch (error) {
      fail(error);
    }
  });
  /** @param {{ id?: number, method: string, params?: object }} message */
  function send(message) {
    if (failure) throw failure;
    child.stdin.write(JSON.stringify({ jsonrpc: '2.0', ...message }) + '\n');
  }
  /** @param {string} method @param {object} params */
  async function request(method, params) {
    assert(!pending, 'MCP requests are sequential');
    const response = /** @type {PromiseWithResolvers<McpResult>} */ (Promise.withResolvers());
    pending = { ...response, id: ++id };
    const timer = setTimeout(() => response.reject(new Error(`MCP timeout: ${method}: ${stderr}`)), timeout);
    try {
      send({ id, method, params });
      return await response.promise;
    } finally {
      pending = undefined;
      clearTimeout(timer);
    }
  }
  return {
    async start() {
      const result = await request('initialize', {
        protocolVersion: '2024-11-05', capabilities: {},
        clientInfo: { name: 'bloodwright-cli-mcp-benchmark', version: '1.0.0' },
      });
      assert(result.capabilities?.tools, 'Server does not advertise MCP tools');
      send({ method: 'notifications/initialized' });
    },
    /** @param {string} name @param {object} args */
    async call(name, args) {
      const result = await request('tools/call', { name, arguments: args });
      assert(Array.isArray(result.content), 'Expected MCP content blocks');
      assert(result.content.every(block => block.type === 'text'), 'Unexpected non-text MCP content');
      const texts = result.content.map(block => block.text);
      assert(!result.isError, `${name}: ${texts.join('\n')}`);
      return texts;
    },
    /** @param {string} tool */
    async close(tool) {
      try {
        if (!failure) await this.call(tool, {});
      } finally {
        child.stdin.end();
        if (!await Promise.race([exited.then(() => true), delay(2_000, false, { ref: false })])) {
          child.kill('SIGKILL');
          await exited;
        }
      }
    },
  };
}

/** @param {string} arm @param {ToolOptions} options @returns {BrowserTool} */
function createTool(arm, { env, dir, deps, chrome }) {
  const bloodwright = arm.startsWith('bloodwright');
  if (arm.endsWith('-mcp')) {
    const flags = bloodwright ? [cli, 'mcp', '--engine', 'chromium'] : [
      join(deps, '@playwright/mcp/cli.js'), '--headless', '--isolated', '--executable-path', chrome,
    ];
    const client = createMcp(process.execPath, flags, env);
    /** @param {string} name @param {object} args */
    const call = (name, args) => client.call('browser_' + name, args);
    return {
      start: () => client.start(),
      open: url => call(bloodwright ? 'open' : 'navigate', { url }),
      snapshot: () => call('snapshot', bloodwright ? { diff: true } : {}),
      fill: (target, value) => bloodwright ? call('fill', { target, value }) : call('type', { target, text: value }),
      click: target => call('click', { target }),
      close: () => client.close('browser_close'),
    };
  }

  /** @param {...string} args */
  async function command(...args) {
    const entry = bloodwright
      ? [cli, '--daemon-dir', join(dir, 'daemon')]
      : [join(deps, 'agent-browser/bin/agent-browser.js'), '--namespace', basename(dir)];
    const { stdout, stderr } = await run(process.execPath, [...entry, ...args], { env, timeout, maxBuffer: 4 * mib, encoding: 'utf8' });
    return [stdout, stderr].filter(Boolean);
  }
  return {
    start() {},
    open: url => bloodwright ? command('open', url, '--engine', 'chromium') : command('open', url),
    snapshot: first => bloodwright ? command('snapshot', '--diff')
      : first ? command('snapshot') : command('diff', 'snapshot'),
    fill: (target, value) => command('fill', target, value),
    click: target => command('click', target),
    async close() {
      if (bloodwright) await command('daemon', 'stop');
      else await command('close');
    },
  };
}

/** @param {number} supervisor */
async function processScope(supervisor) {
  const children = await processChildren();
  const roots = [...(children.get(supervisor) ?? []).filter(pid => pid !== process.pid),
    ...(children.get(process.pid) ?? [])];
  const pids = new Set(roots);
  for (const pid of pids) for (const child of children.get(pid) ?? []) pids.add(child);
  return { children, roots, pids };
}

/** @param {number} supervisor */
async function waitForExit(supervisor) {
  let terminated = false;
  for (let i = 0; i < 100; i++) {
    const { pids } = await processScope(supervisor);
    if (!pids.size) return terminated;
    if (i >= 25) {
      terminated = true;
      for (const pid of pids) {
        try { process.kill(pid, 'SIGKILL'); } catch (error) {
          if (!(error instanceof Error && 'code' in error && error.code === 'ESRCH')) throw error;
        }
      }
    }
    await delay(interval);
  }
  throw new Error('Could not clean up all trial processes');
}

/** @param {string} arm @param {boolean} first @param {string[]} texts @param {string} expected @param {string} [absent] */
function validateSnapshot(arm, first, texts, expected, absent) {
  const text = texts[0] ?? '';
  const visible = text.split('\n').filter(line => !/^\s*-\s+-\s/.test(line) && !/^\s*-\s{2,}/.test(line)).join('\n');
  assert(visible.includes(expected), `Snapshot missing "${expected}":\n${text}`);
  if (absent) assert(!visible.includes(absent), `Snapshot still shows "${absent}":\n${text}`);
  if (arm.startsWith('bloodwright')) {
    if (first) assert(/^- RootWebArea/m.test(text), 'Expected a full initial Bloodwright snapshot');
    else assert(/^\+\s+.*\S/m.test(text), 'Expected a non-empty Bloodwright diff');
  }
}

/**
 * @param {string} arm
 * @param {string} task
 * @param {Fixture} fixture
 * @param {string} url
 * @param {TrialContext} context
 * @param {() => Promise<unknown>} post
 */
async function executeTrial(arm, task, fixture, url, context, post) {
  const { supervisor, chrome, deps } = context;
  assert.equal((await processScope(supervisor)).pids.size, 0, 'Trial began with leftover processes');
  const dir = await mkdtemp('/tmp/bw-cli-mcp-');
  const env = { ...process.env };
  for (const key of Object.keys(env)) {
    if (/^(AGENT_BROWSER_|BLOODWRIGHT_|PLAYWRIGHT_MCP_)|^(https?|all|no)_proxy$/i.test(key)) delete env[key];
  }
  Object.assign(env, {
    HOME: dir, TMPDIR: dir, XDG_CONFIG_HOME: join(dir, 'config'),
    XDG_CACHE_HOME: join(dir, 'cache'), XDG_DATA_HOME: join(dir, 'data'), NO_COLOR: '1',
    BLOODWRIGHT_BROWSER_PATH: chrome, AGENT_BROWSER_EXECUTABLE_PATH: chrome,
  });
  const peak = { pssMiB: 0, rssMiB: 0, processes: 0, chromeProcesses: 0, samples: 0 };
  async function sample() {
    const { children, roots, pids } = await processScope(supervisor);
    const measurements = await Promise.all(roots.map(pid => sampleMemory(pid, children)));
    const binaries = await Promise.all([...pids].map(async pid => {
      try { return await readlink(`/proc/${pid}/exe`); } catch (error) {
        if (!(error instanceof Error && 'code' in error && typeof error.code === 'string'
          && ['ENOENT', 'ESRCH', 'EACCES'].includes(error.code))) throw error;
      }
    }));
    peak.samples++;
    for (const [key, source] of /** @type {const} */ ([['pssMiB', 'pssMiB'], ['rssMiB', 'rssMiB'], ['processes', 'processCount']])) {
      peak[key] = Math.max(peak[key], measurements.reduce((sum, reading) => sum + reading[source], 0));
    }
    peak.chromeProcesses = Math.max(peak.chromeProcesses, binaries.filter(binary => binary === chrome).length);
  }
  const stop = new AbortController();
  const output = [];
  let tool;
  let latencyMs;
  const start = performance.now();
  const sampling = (async () => {
    while (!stop.signal.aborted) {
      await sample();
      await delay(interval, undefined, { signal: stop.signal }).catch(error => {
        if (!stop.signal.aborted) throw error;
      });
    }
  })();
  void sampling.catch(() => {});
  try {
    tool = createTool(arm, { env, dir, deps, chrome });
    await tool.start();
    output.push(...await tool.open(url));
    let first = true;
    for (const [action, target, value] of fixture.steps) {
      try {
        if (action === 'snapshot') {
          const texts = await tool.snapshot(first);
          validateSnapshot(arm, first, texts, target, value);
          output.push(...texts);
          first = false;
        } else if (action === 'fill') {
          output.push(...await tool.fill(target, value));
        } else {
          output.push(...await tool.click(target));
        }
      } catch (error) {
        throw new Error(`${action} ${target}: ${error instanceof Error ? error.message : String(error)}`, { cause: error });
      }
    }
    latencyMs = performance.now() - start;
    stop.abort();
    await sampling;
    await sample();
    assert(peak.pssMiB > 0 && peak.rssMiB > 0 && peak.chromeProcesses > 0, 'Incomplete process/browser memory sample');
    assert.deepEqual(await post(), fixture.expected, 'Fixture completion payload');
  } finally {
    stop.abort();
    try {
      await sampling;
    } finally {
      try {
        await tool?.close();
      } finally {
        try {
          assert.equal(await waitForExit(supervisor), false, 'Trial required forced process cleanup');
        } finally {
          await rm(dir, { recursive: true, force: true });
        }
      }
    }
  }
  return {
    arm, task, latencyMs, tokens: output.reduce((sum, text) => sum + context.countTokens(text), 0),
    chars: output.reduce((sum, text) => sum + text.length, 0),
    toolCalls: fixture.steps.length + 1, peakPssMiB: peak.pssMiB, peakRssMiB: peak.rssMiB,
    peakProcesses: peak.processes, observedChromeProcesses: peak.chromeProcesses, samples: peak.samples,
  };
}

function fixtureServer() {
  /** @type {(PromiseWithResolvers<unknown> & { task: string }) | undefined} */
  let pending;
  const server = createServer(async (request, response) => {
    const task = request.url?.slice(1);
    const watched = pending;
    if (request.method === 'GET' && task !== undefined && Object.hasOwn(fixtures, task)) {
      response.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
      response.end(fixturePage(fixtures[task]));
    } else if (request.method === 'POST' && watched && task === watched.task) {
      try {
        let body = '';
        for await (const chunk of request) {
          body += chunk;
          if (body.length > 4096) throw new Error('Oversized fixture response');
        }
        watched.resolve(JSON.parse(body));
        response.writeHead(204).end();
      } catch (error) {
        watched.reject(error);
        response.writeHead(400).end();
      }
    } else {
      response.writeHead(404).end();
    }
  });
  return {
    server,
    async listen() {
      await new Promise((resolve, reject) => server.once('error', reject).listen(0, '127.0.0.1', () => resolve(undefined)));
      const address = server.address();
      assert(address && typeof address !== 'string', 'Expected a TCP fixture address');
      return `http://127.0.0.1:${address.port}`;
    },
    /** @param {string} task */
    watch(task) {
      const completion = Promise.withResolvers();
      pending = { task, ...completion };
      void completion.promise.catch(() => {});
      return async () => {
        const cancel = new AbortController();
        try {
          return await Promise.race([completion.promise, delay(2_000, undefined, { signal: cancel.signal }).then(() => {
            throw new Error('Fixture did not report completion');
          })]);
        } finally {
          cancel.abort();
        }
      };
    },
  };
}

/** @param {string} dir @param {string} name */
async function version(dir, name) {
  return JSON.parse(await readFile(join(dir, name, 'package.json'), 'utf8')).version;
}

/** @param {Trial[]} trials */
function summarize(trials) {
  /** @param {number[]} values */
  function median(values) {
    return values.sort((a, b) => a - b)[Math.floor(values.length / 2)];
  }
  return Object.keys(fixtures).flatMap(task => arms.map(arm => {
    const group = trials.filter(trial => trial.arm === arm && trial.task === task);
    return {
      task, arm, runs: group.length,
      tokens: median(group.map(trial => trial.tokens)),
      latencyMs: median(group.map(trial => trial.latencyMs)),
      peakPssMiB: median(group.map(trial => trial.peakPssMiB)),
      peakRssMiB: median(group.map(trial => trial.peakRssMiB)),
    };
  }));
}

/** @param {number} supervisor */
async function main(supervisor) {
  assert.equal(supervisor, process.ppid, 'Benchmark worker must run under the subreaper');
  const chrome = await realpath(options.chrome);
  const deps = resolve(options.deps, 'node_modules');
  const { countTokens } = await import(pathToFileURL(join(deps, 'gpt-tokenizer/esm/encoding/o200k_base.js')).href);
  const fixture = fixtureServer();
  const origin = await fixture.listen();
  const trials = [];
  const runs = options.smoke ? 1 : 3;
  try {
    for (let round = 0; round < runs; round++) {
      for (const [task, config] of Object.entries(fixtures)) {
        const order = round === 1 ? arms.toReversed() : round === 2 ? [...arms.slice(2), ...arms.slice(0, 2)] : arms;
        for (const arm of order) {
          const post = fixture.watch(task);
          const result = await executeTrial(arm, task, config, origin + '/' + task, {
            supervisor, chrome, deps, countTokens,
          }, post).catch(error => {
            throw new Error(`Run ${round + 1} ${task} ${arm}: ${error.message}`, { cause: error });
          });
          trials.push({ run: round + 1, ...result });
          console.log(`PASS ${round + 1}/${runs} ${task} ${arm}: ${result.tokens} tokens, ${result.latencyMs.toFixed(1)} ms, ${result.peakPssMiB.toFixed(1)} MiB PSS`);
        }
      }
    }
  } finally {
    fixture.server.closeAllConnections();
    await new Promise(resolve => fixture.server.close(resolve));
  }
  const results = {
    runs,
    environment: {
      node: process.version, linux: release(), arch: process.arch, cpu: cpus()[0]?.model,
      logicalCpus: cpus().length, cpuAffinity: availableParallelism(), hostMemoryMiB: Math.round(totalmem() / mib),
      chrome, chromeVersion: execFileSync(chrome, ['--version'], { encoding: 'utf8' }).trim(),
      bloodwrightRevision: execFileSync('git', ['rev-parse', 'HEAD'], { cwd: root, encoding: 'utf8' }).trim(),
      bloodwright: await version(join(root, 'packages'), 'bloodwright'),
      bloodwrightPlaywright: await version(join(root, 'packages/bloodwright/node_modules'), 'playwright'),
      agentBrowser: await version(deps, 'agent-browser'),
      playwrightMcp: await version(deps, '@playwright/mcp'),
      playwrightMcpPlaywright: await version(deps, 'playwright'),
      gptTokenizer: await version(deps, 'gpt-tokenizer'),
    },
    methodology: {
      encoding: 'o200k_base', sampleIntervalMs: interval, browserMemoryUnit: 'MiB',
      tokenScope: 'Per tool response: CLI stdout/stderr or MCP text content blocks; no requests, handshake, or cleanup.',
      latencyScope: 'Cold tool startup through final snapshot response; no tokenization, fixture-server startup, verification POST wait, or cleanup.',
      memoryScope: 'Peak sampled summed PSS and summed RSS independently across tool processes and all descendants (including reparented daemons and Chrome helpers), not benchmark/fixture processes.',
    },
    medians: summarize(trials),
    trials,
  };
  console.log('| Task | Arm | Tokens | Latency (ms) | Peak PSS (MiB) | Peak RSS (MiB) |');
  console.log('| --- | --- | ---: | ---: | ---: | ---: |');
  for (const row of results.medians) {
    console.log(`| ${fixtures[row.task].name} | ${row.arm} | ${row.tokens} | ${row.latencyMs.toFixed(1)} | ${row.peakPssMiB.toFixed(1)} | ${row.peakRssMiB.toFixed(1)} |`);
  }
  console.log(JSON.stringify(results.environment));
  const output = options.output ?? (options.smoke ? undefined : join(root, 'benchmarks/cli-mcp-results.json'));
  if (output) await writeFile(output, JSON.stringify(results, null, 2) + '\n');
}

assert.equal(process.platform, 'linux', 'This benchmark requires Linux /proc');
if (process.env.BW_SUBREAPER) {
  await main(Number(process.env.BW_SUBREAPER));
} else {
  const child = spawn('python3', ['-c', subreaper, process.execPath, file, ...process.argv.slice(2)], { stdio: 'inherit' });
  child.on('error', error => { throw error; });
  child.on('exit', (code, signal) => { process.exitCode = code ?? (signal ? 1 : 0); });
}
