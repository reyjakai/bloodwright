# Architecture and roadmap

<p align="center">
  <img src="assets/architecture.png" alt="Inside Bloodwright v0.11.0 — Architecture & Speed Engine" width="100%">
</p>

Bloodwright `v0.11.0` targets any browser that exposes Chrome DevTools Protocol (CDP), pairing a standalone **1.36 MB native Blood + C binary** (`driver/`) featuring a **16-worker multi-threaded daemon + `BwSharedBrowserPool`** (sharing 1 headless Chromium host across concurrent sessions with isolated in-memory `BrowserContext`s, **2-slot pre-warmed standby tabs** under opt-in `--keep-warm` with `pending_browser_ctx` cross-context isolation, bounded background ephemeral profile cleanup `bw_async_rmdir`, fast sole-ref Job-Object teardown, SWAR 64-bit JSON/Base64, `3.27 MB` active driver RSS, zero Node.js runtime) with a **sub-second parallel E2E runner** (`bloodwright test`) featuring **1-packet RFC 6455 &amp; pipe CDP batching** (`encodeWsTextBatch`, `CDPClient.sendBatch`), opt-in `--in-process` single-isolate concurrent scheduling, opt-in warm persistent `--daemon` mode (warm Node + Chrome + pre-warmed `BrowserContext`/`Page` standby pool + `?bw_run=N` ESM cache-busting + 256-bit token auth), `--threads` (`node:worker_threads`), proactive `browserReady` push, synchronous `module.registerHooks`, persistent isolated-world inspection, smart `:hover` CSS analysis, and fail-closed ping-pong page recycling. The JS/TS and Python SDKs also preserve full drop-in Playwright APIs over local or remote CDP browsers.

## Blood and Blood Browser

[Blood](https://github.com/anomalyco/blood) is a pre-alpha systems language that compiles to native binaries and Wasm/WASI. It uses affine ownership without a language-level garbage collector, typed effects and capabilities for expressing authority, and structured concurrency for task lifecycles. Its C ABI lets the project integrate established native libraries. This makes Blood a candidate for small, predictable automation processes, not a guarantee of low memory use or isolation. The upstream ownership checker can still accept some unsafe code, and there are no pre-1.0 compatibility guarantees. The researched platform targets are Linux x86-64 and Apple Silicon macOS, with experimental Windows x86-64 support.

Yahia Bakour's [Blood Browser](https://github.com/context-dot-dev/blood-browser) is an optional low-memory backend (`--engine blood`). It is a standalone headless browser (`26.3 MiB` binary vs `280.6 MiB` Chromium bundle) with its own HTML, DOM, CSS/layout, rendering, and JavaScript engine. Its JavaScript VM has its own garbage collector. A front-end process manages clients and contexts, while each worker runs a browsing-context group. Workers contain crashes but are not sandboxed.

In empirical `v0.11.0` Linux x86_64 benchmarks (`blood-browser 0.1.12` vs `chrome-headless-shell 159.0.8154.112` on identical local fixtures):
- **Parity**: `blood-browser 0.1.12` passed **19/19** Playwright parity evals (`1,555 ms` total vs `2,355 ms` Chromium), **7/7** CLI workloads, **40/40** parallel E2E Taskboard tests (`0.96 s` cold), and **4/4** MCP tasks.
- **Cold-start, screenshots &amp; memory**: Blood Browser delivered **4.59&times; faster cold starts** (`28.1 ms` vs `129.0 ms`), **5.71&times; faster full-page screenshots** (`73.2 ms` vs `418.3 ms`), **3.90&times; faster 5-parallel reads** (`48.1 ms` vs `187.8 ms`), and **83&ndash;95% lower PSS memory** (`20&ndash;48 MiB` PSS vs `238&ndash;392 MiB` Chromium; `208 MiB` vs `634 MiB` on 40-test E2E).
- **Trade-offs**: Pre-warmed Chromium (`--warm` / `--daemon`) still leads dense multi-step interactive MCP (`44&ndash;150 ms` vs `126&ndash;367 ms`) and warmed E2E (`0.69 s` vs `0.96 s`), Blood Browser's Windows `v0.1.12` build does not yet expose CDP (Linux/WSL only), and Blood Browser uses unaudited TLS without OS worker sandboxing — use it only with trusted fixtures and no credentials. See the [security policy](../SECURITY.md).

## Playwright integration boundary

```text
Native MCP / CLI / Daemon: AI Agent or CLI ──→ native Blood + C binary (1.36 MB) ──→ CDP ──→ selected browser
Parallel E2E Runner:       @playwright/test ─→ --in-process / --daemon + 1-pkt WS ─→ CDP ──→ selected browser
Drop-in SDK Adapters:      Playwright API  ──→ bloodwright-core / Python SDK      ─→ CDP ──→ selected browser
```

The [Playwright](https://github.com/microsoft/playwright) research inventory counted **34 top-level client/server RPC channels** and **116 distinct Chromium CDP commands across 20 domains**. Those counts are a snapshot, not protocol limits. The adapters launch locally with a temporary profile and a loopback-only ephemeral CDP port, or attach over WebSocket to an existing browser without taking ownership. The future native server targets the higher-level Playwright RPC object model: it replaces the Node.js driver while continuing to talk CDP to different browser backends.

CDP coverage alone is insufficient. Playwright's in-page `InjectedScript` depends on observable DOM, layout, and accessibility behavior for locators, actionability (including stability and hit-target checks), and ARIA snapshots. Compatibility tests must check those semantics and the assertion retry behavior that relies on them, not only whether a command succeeds. See the [migration guide](MIGRATION.md) for both integration seams.

For Python, install the [PyPI package](https://pypi.org/project/bloodwright/) for raw CDP, or add the `playwright` extra for the sync and async adapters. See the [Python package guide](../python/README.md) for installation and examples.

## Benchmark protocol

1. Compare the stock Playwright driver, raw CDP, and eventually the native Blood driver with the **same** Chrome/Chromium binary first to isolate driver cost. Separately, compare browser backends with the same driver and fixture. Cover blank tabs, scripted SPA navigation, and repeated `ariaSnapshot` calls where supported. Match host, versions, inputs, flags, concurrency, and rendering settings; report the workload and run count.
2. Run each full stack in an isolated cgroup and report peak memory (Linux cgroup v2 `memory.peak`). At equivalent checkpoints, collect proportional set size (PSS) from `/proc/<pid>/smaps_rollup` for the process tree and tabulate browser, driver, and client separately. Do not compare summed RSS across multi-process browsers: shared pages can be counted more than once. Peak cgroup memory and point-in-time PSS answer different questions.
3. Repeat startup and workload measurements and report latency alongside memory, including enough data to see variation. Publish the fixtures and commands so another contributor can reproduce the results.

Initial baseline: headless Chrome for Testing with one blank tab measured 295.5 MiB PSS across 12 processes (1,159.0 MiB summed RSS); a second blank tab added 17.6 MiB PSS. This excludes the Node driver, test workers, and FFmpeg. On Linux x86_64 (`palantir`), `blood-browser 0.1.12` measured `20.2 MiB` PSS (`32.8 MiB` RSS) for a cold blank-tab CLI run vs `392.4 MiB` PSS (`413.7 MiB` RSS) for `chrome-headless-shell 159.0.8154.112` under the exact same `bloodwright v0.11.0` driver.

## Roadmap

| Phase | Deliverables |
| --- | --- |
| **1. Repository foundation** | Publish the project scope, contribution and disclosure policies, migration paths, license, and secret-scanning CI. |
| **2. Drop-in SDK and benchmarks (released in `0.1.0`)** | JS/TS and Python adapters and raw CDP clients for Chrome-family browsers, Blood Browser, and remote CDP endpoints, plus the agent CLI and MCP server. Chrome tests cover launch, attach, and cleanup. The [benchmark harness](../benchmarks/README.md) reproduces memory and latency comparisons, and the [parity eval](../evals/parity/README.md) checks Playwright behavior on Chromium in CI. |
| **3. Parity and computer use (current)** | Cover the Chromium CDP inventory, locators and actionability, assertion retries, ARIA snapshots and element references, bounding boxes, network routing, initialization scripts and exposed functions, screenshots, and PDF. Test capabilities across backends and fix or upstream gaps. |
| **4. Production hardening and native RPC** | Implement Playwright RPC in Blood for stock clients and Playwright Test without depending on the Node.js driver. Use audited TLS for native connections. Address the optional Blood Browser backend's worker isolation separately from the framework's own security. |
| **Later: WebDriver BiDi backends** | Add BiDi alongside CDP in the launcher, direct client, CLI, and MCP server so BiDi-only browsers such as [Hemoglobin](https://github.com/G-man3207/Hemoglobin) get Bloodwright's launch controls. Until then they run through stock Playwright's `firefox` with the `moz-firefox` channel. |
