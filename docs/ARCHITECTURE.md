# Architecture and roadmap

Bloodwright starts by changing the browser underneath stock Playwright, not by rewriting the Playwright bindings or building another browser engine. The goal is a low-resource replacement with the same API surface; parity is a goal, not a property of this scaffold.

## Blood and Blood Browser

[Blood](https://github.com/anomalyco/blood) is a pre-alpha systems language that compiles to native binaries and Wasm/WASI. It uses affine ownership without a language-level garbage collector, typed effects and capabilities for expressing authority, and structured concurrency for task lifecycles. Its C ABI lets the project integrate established native libraries. This makes Blood a candidate for small, predictable automation processes, not a guarantee of low memory use or isolation. The upstream ownership checker can still accept some unsafe code, and there are no pre-1.0 compatibility guarantees. The researched platform targets are Linux x86-64 and Apple Silicon macOS, with experimental Windows x86-64 support.

Yahia Bakour's [Blood Browser](https://github.com/context-dot-dev/blood-browser) is a standalone headless browser with its own HTML, DOM, CSS/layout, rendering, and JavaScript engine. Its JavaScript VM has its own garbage collector. A front-end process manages clients and contexts, while each worker runs a browsing-context group. Workers contain crashes but are not sandboxed. Upstream reports roughly 71% WPT harness and 67% reftest pass rates; complex sites and edge cases need targeted compatibility work. See the [security policy](../SECURITY.md) for TLS and isolation limits.

## Playwright integration boundary

```text
Playwright client / test runner → stock Playwright driver → CDP → Blood Browser
                                                    WebSocket or NUL-delimited pipe
```

The [Playwright](https://github.com/microsoft/playwright) research inventory counted **34 top-level client/server RPC channels** and **116 distinct Chromium CDP commands across 20 domains**. Those counts are a snapshot, not protocol limits. The initial path reuses the driver and exercises its CDP requests, events, and launch flags against Blood Browser. The future native server targets the higher-level Playwright RPC object model.

CDP coverage alone is insufficient. Playwright's in-page `InjectedScript` depends on observable DOM, layout, and accessibility behavior for locators, actionability (including stability and hit-target checks), and ARIA snapshots. Compatibility tests must check those semantics and the assertion retry behavior that relies on them, not only whether a command succeeds. See the [migration guide](MIGRATION.md) for both integration seams.

## Benchmark protocol

1. Compare Blood Browser with stock Playwright Chromium on the same host, pinned versions, and identical inputs. Cover blank tabs, scripted SPA navigation, and repeated `ariaSnapshot` calls on trusted fixtures. Match flags, concurrency, and rendering settings; report platform, versions, workload, and run count.
2. Run each full stack in an isolated cgroup and report peak memory (Linux cgroup v2 `memory.peak`). At equivalent checkpoints, collect proportional set size (PSS) from `/proc/<pid>/smaps_rollup` for the process tree and tabulate browser, driver, and client separately. Do not compare summed RSS across multi-process browsers: shared pages can be counted more than once. Peak cgroup memory and point-in-time PSS answer different questions.
3. Repeat startup and workload measurements and report latency alongside memory, including enough data to see variation. Publish the fixtures and commands so another contributor can reproduce the results.

Initial baseline: headless Chrome for Testing with one blank tab measured 295.5 MiB PSS across 12 processes (1,159.0 MiB summed RSS); a second blank tab added 17.6 MiB PSS. This excludes the Node driver, test workers, and FFmpeg. Upstream Blood Browser crawl figures use a different workload, so they cannot establish Bloodwright's savings against this baseline.

## Roadmap

| Phase | Deliverables |
| --- | --- |
| **1. Repository foundation (current)** | Publish the project scope, contribution and disclosure policies, migration paths, license, and secret-scanning CI. |
| **2. Drop-in SDK and benchmarks** | Build JS/TS and Python wrappers to manage Blood Browser and use stock Playwright CDP or executable override. Publish reproducible memory and latency benchmarks. |
| **3. Parity and computer use** | Cover the Chromium CDP inventory, locators and actionability, assertion retries, ARIA snapshots and element references, bounding boxes, network routing, initialization scripts and exposed functions, screenshots, and PDF. Fix or upstream gaps found by the suite. |
| **4. Production hardening and native RPC** | Integrate audited TLS through the Blood C ABI, add OS-level worker sandboxing, and implement Playwright RPC in Blood for stock clients and Playwright Test. Measure which workflows can avoid running a separate Node automation server. |
