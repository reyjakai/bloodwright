# Memory and latency benchmark

Use Linux with readable `/proc/<pid>/smaps_rollup`, Node 22, and Chrome for Testing. Set
`BLOODWRIGHT_BENCH_CHROME` to that executable (defaults to `google-chrome` on PATH).
For all five configurations, install Blood Browser on PATH or set
`BLOODWRIGHT_BENCH_BLOOD` to its executable. If Blood Browser is not found, both Blood
configurations are listed as skipped.

```sh
npm ci --ignore-scripts --prefix packages/bloodwright
node benchmarks/run.mjs --smoke
node benchmarks/run.mjs --runs 5 --json results.json --markdown results.md
```

`--smoke` runs all three workloads once for each of the three Chrome configurations.
The default is three runs per configuration/workload. The reports use medians of
successful trials; JSON includes individual timings, PSS, RSS, private and committed
memory, and sampled process counts. Failed trials are reported and produce exit status 1; usage/setup errors
produce status 2.

- **Blank tab:** time to launch the browser and open a configured page, excluding
  Node process startup and cleanup. Verify the page is blank.
- **SPA navigation:** navigate from the local landing page to the form fixture,
  enter text, toggle a checkbox, and verify the form state with DOM evaluation.
  This is a synthetic navigation/form workload, not a complete SPA.
- **Computer-use loop:** five rounds of accessibility snapshot, PNG screenshot,
  coordinate click, and DOM evaluation. Check the button name, screenshot
  signature and size, and click counter. This does not run a model.

The workloads have no external page dependencies and use the parity fixture server
on loopback. Every trial has a fresh worker, browser/profile and 800×600 page.
The workloads use the same fixture input and invariants, not identical wire calls
(e.g. Playwright ARIA snapshot vs. raw CDP AX tree). Playwright's stock defaults
differ from the Bloodwright low-memory launch; that comparison is end to end,
not driver-only. Within each Bloodwright browser
pair, executable and launch flags match. Chrome runs with its sandbox disabled,
as in stock Playwright by default;
run the harness only with trusted local fixtures.

Browser startup PSS samples the browser process tree. Total PSS also includes the
fresh Node worker (including Playwright's driver when used), not the parent runner
or fixture server. Each sample sums four metrics over the process tree:

- **PSS:** resident memory with shared pages apportioned across processes.
- **RSS:** resident memory with shared pages counted once per process, so it
  overstates multi-process browsers such as Chrome.
- **Private:** resident pages no other process maps (USS).
- **Committed:** `VmData` + `VmStk` from `/proc/<pid>/status`, private writable
  address space whether or not it is resident. This is the closest per-process
  Linux analog to Windows commit charge (Private Bytes), not the same counter:
  Linux overcommits, so allocators that reserve large writable regions upfront
  score high here even when little of it is touched.

Exited processes are omitted. Each peak column is the largest value of that metric
across startup, workload samples at roughly 50 ms intervals, and steady, so peaks
can come from different samples; brief spikes or processes that reparent between
samples can be missed. Steady is sampled after the workload
and before cleanup; for a blank tab, startup, peak and steady are the same sample.

Expect browser memory to dominate, with direct CDP potentially reducing client
overhead. Browser startup and PNG encoding can dominate latency; this harness
does not attribute causality to any one component. Run on an idle host and record
browser versions, runtime, CPU/memory constraints and trial spread. Trial order
reverses on alternate runs. Three runs are a baseline, not enough on their own for
a comparative performance claim under pstack's five-alternating-run checklist.

## Stateful CLI and MCP comparison

On Linux, use Node 22.4+, Python 3 (for a Linux child subreaper), and a headless
Chrome for Testing binary with a working sandbox. From the repo root:

```sh
npm ci --ignore-scripts --prefix packages/bloodwright
npm install --prefix /tmp/bw-bench-deps --no-audit --no-fund --save-exact \
  agent-browser@0.45.1 @playwright/mcp@0.0.88 gpt-tokenizer@4.1.2
node benchmarks/cli-mcp-bench.mjs --smoke --chrome /path/to/chrome
node benchmarks/cli-mcp-bench.mjs --chrome /path/to/chrome
```

Omit `--chrome` to use the pinned Chrome for Testing binary on the original
benchmark host; `--deps` overrides the temporary npm prefix. Full runs write
`benchmarks/cli-mcp-results.json` with versions, every trial, and per-task
medians of three runs. Use `--output` to choose a different report path.

The four arms drive the same local Dashboard CRUD, E-commerce Cart, and
Settings Wizard steps using stable CSS targets, with four explicit snapshot
checkpoints and final form-state verification per task. This is a scripted
tool comparison, not a model or autonomous-agent benchmark. Each trial uses a
fresh profile and tool process or daemon; arms run serially in varying order.
All use the same headless browser binary, but tool defaults (browser flags,
waits, and response formatting) differ. Bloodwright uses its source checkout
and diff-only snapshots; agent-browser uses a baseline followed by its native
`diff snapshot`; Playwright MCP uses explicit full snapshots and its default
action responses, including any automatic page updates it returns.

- **Tokens:** exact `o200k_base` counts summed separately for each CLI output
  stream or MCP text block; excludes commands, schemas, RPC framing, and
  cleanup. This is tool-output volume, not a model provider's billable tokens.
- **Latency:** tool startup/initialization through the final snapshot;
  excludes fixture setup, tokenization, post-task verification, and teardown.
- **Memory:** independently observed peak PSS and peak summed RSS in MiB, from
  `/proc/<pid>/smaps_rollup` sampled with a 20 ms delay between samples. Includes
  tool subprocesses, reparented daemons, and all Chrome descendants; excludes
  the fixture, sampler, and supervisor. This is not a cgroup memory peak:
  sampling can miss short spikes, and summed RSS double-counts shared pages.
  Prefer PSS for cross-tool comparison.

Three runs are descriptive, not enough to establish a general performance
ranking. Results are specific to the fixtures, host, and tool versions.

## Real Playwright Test suites

`suite.mjs` times a whole test suite under several configurations, so you can check
a speed or memory claim on your own app. Each configuration is a shell command; runs
alternate the order (A B C, then C B A) and each run's process group is stopped
before the next, so leftover dev servers can't leak into it. It reports elapsed
time, peak PSS of the browser processes the command started, and Playwright's
passed/failed/flaky counts plus `Test timeout of …ms exceeded` errors.

```sh
node benchmarks/suite.mjs --runs 5 --cwd /path/to/app \
  --config 'playwright=npx playwright test' \
  --config 'bloodwright-chromium=cd ../app-bloodwright && npx playwright test' \
  --json suite.json --markdown suite.md --logs suite-logs
```

For the Bloodwright configurations, use a second checkout of the app with
`@playwright/test` imports swapped for `bloodwright-core/test`, and pass
`bloodwright: { engine: 'chromium' }` (or `executablePath`) in `use` so auto-detect
can't pick Blood Browser. A test that times out is still counted once as failed, so
compare elapsed time only when both configurations pass the same tests. Record the
app commit, Node, browser builds and paths, `bloodwright-core` version, worker
count, CPU count and RAM with the results.
