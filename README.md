![Bloodwright](docs/assets/banner.png)

<p align="center">
  <strong>Bring any CDP browser. Keep your Playwright code.</strong><br>
  Run Playwright on Chrome, Chromium, Edge, Brave, Blood Browser, or a remote CDP endpoint.
</p>

<p align="center">
  <a href="https://www.npmjs.com/package/bloodwright-core"><img alt="npm: bloodwright-core" src="https://img.shields.io/npm/v/bloodwright-core?label=bloodwright-core"></a>
  <a href="https://pypi.org/project/bloodwright/"><img alt="PyPI: bloodwright" src="https://img.shields.io/pypi/v/bloodwright?label=bloodwright"></a>
  <a href="https://pepy.tech/projects/bloodwright"><img alt="PyPI downloads: bloodwright" src="https://static.pepy.tech/badge/bloodwright"></a>
  <a href="https://www.npmjs.com/package/bloodwright-core"><img alt="npm downloads/month: bloodwright-core" src="https://img.shields.io/npm/dm/bloodwright-core"></a>
  <a href="LICENSE"><img alt="Apache 2.0 license" src="https://img.shields.io/badge/license-Apache%202.0-blue"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.3.0"><img alt="Release: v0.3.0" src="https://img.shields.io/badge/release-v0.3.0-2e7d32"></a>
  <img alt="Native binary: ~1 MB Blood + C" src="https://img.shields.io/badge/native-Blood%20%2B%20C%20(~1%20MB)-b71c1c">
  <img alt="Node.js 22.4+" src="https://img.shields.io/badge/Node.js-22.4%2B-3c873a">
  <img alt="Python 3.10+" src="https://img.shields.io/badge/Python-3.10%2B-3776ab">
</p>

<p align="center">
  <a href="#quickstart">Quickstart</a> ·
  <a href="#python">Python</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="docs/MIGRATION.md">Migration</a> ·
  <a href="#limitations-and-caveats">Limitations</a> ·
  <a href="#contribute">Contribute</a>
</p>

**Release [`v0.3.0`](https://github.com/reyjakai/bloodwright/releases/tag/v0.3.0).** Ships a standalone **~1 MB native [Blood](https://github.com/blood-lang/blood) + C** CLI, local daemon, and stdio MCP server (`bloodwright.exe` for Windows x64, `bloodwright-linux-x86_64` for Linux x64) with **zero Node.js runtime**, a Chromium isolated-world ARIA engine, full 20-tool Playwright parity, and **10.5×–15.5× faster** real-world latency than `@playwright/mcp` (beating even direct in-process `playwright-api` by up to **1.68×**). The JS/TS Playwright adapter (`bloodwright-core`), `bloodwright-core/direct`, `bloodwright test`, and Python (`bloodwright`) packages are also included. Blood Browser is optional; it uses unaudited TLS and its workers are not a security sandbox — use it only with trusted fixtures and no credentials. See the [security policy](SECURITY.md).

## Quickstart

### Native Binary (`v0.3.0` — Zero Node.js, Recommended for MCP & CLI)

Download the prebuilt binary from [GitHub Releases (`v0.3.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.3.0) (`bloodwright.exe` on Windows x64 or `bloodwright-linux-x86_64` on Linux x64) and put it on your `PATH`:

```sh
# Stateful CLI (auto-starts a native local daemon)
bloodwright open https://example.com
bloodwright snapshot
bloodwright click @e2

# MCP stdio server (GitHub Copilot, Claude, T3 Code, Cursor, etc.)
bloodwright mcp
```

Example MCP config (`mcp.json` / Copilot / Claude / T3 Code):

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp"]
    }
  }
}
```

### JavaScript / TypeScript

Install a CDP-compatible browser. With Chrome or Chromium on your PATH, `engine: 'chromium'` (Python: `engine="chromium"`) selects a Chromium-family browser even if Blood Browser is installed.

```sh
npm install bloodwright-core playwright
```

```ts
import { chromium } from 'bloodwright-core';
const browser = await chromium.launch({ engine: 'chromium' });
// Run your Playwright code here.
await browser.close();
```

For direct CDP, the `bloodwright` CLI, or the MCP server, run `npm install bloodwright-core` alone: `playwright` and `@playwright/test` are optional peer dependencies. Without Playwright, the CLI and MCP accept snapshot refs and CSS selectors; Playwright-specific selectors require the optional `playwright` peer.

### Python

For Python 3.10+, install [Bloodwright from PyPI](https://pypi.org/project/bloodwright/) with the optional Playwright adapter:

```sh
pip install 'bloodwright[playwright]'
# Or, in a uv project:
uv add 'bloodwright[playwright]'
```

```python
from bloodwright.sync_api import sync_playwright

with sync_playwright() as p:
    browser = p.chromium.launch(engine="chromium")
    page = browser.new_page()
    page.set_content("<title>Bloodwright quickstart</title>")
    print(page.title())
    browser.close()
```

If you only need raw CDP, use `pip install bloodwright` or `uv add bloodwright` without the extra. See the [Python package guide](python/README.md) for a direct CDP example and the [migration guide](docs/MIGRATION.md#swap-the-import) for async Playwright.

## What's new in `0.3.0`

- **Isolated-world in-page ARIA engine (`__bw_rt`):** Runs inside a dedicated Chromium CDP isolated world (`Page.addScriptToEvaluateOnNewDocument(worldName)` + `Page.createIsolatedWorld`), invisible to page scripts and immune to prototype pollution. Uses Blink `checkVisibility()`, composed Shadow DOM `<slot>` / `display: contents` / same-origin `<iframe>` traversal, and single-string transfer instead of 3+ MB `Accessibility.getFullAXTree` CDP round-trips — cutting 500-row table snapshots by **5–14×** and repeat diffs to **0.5–0.8 ms**.
- **Fused cold-start attach + navigate:** Batches `Page.enable`, `Page.setLifecycleEventsEnabled`, `Runtime.enable`, isolated-world runtime registration, and `Page.navigate` into **1 RTT and 1 syscall** on fresh Chromium targets.
- **Syscall-batched CDP + 64-bit XOR masking:** Coalesces mouse clicks and pipelined typing (up to 256 events) into single `send()`/`write()` calls with reusable TX buffers, rollback on error, and POSIX `EINTR` retry.
- **Zero-polling Windows IPC & `NetworkServiceInProcess2`:** Uses OVERLAPPED Named Pipes (`PIPE_REJECT_REMOTE_CLIENTS`) for browser stderr and manual-reset Named Events for daemon readiness, eliminating 15.6 ms Windows timer quantization stalls.
- **Verified Playwright parity:** Full 20-tool MCP + CLI parity including Shadow DOM (`>` child combinators, `<slot>`), nested `<iframe>`s, exact 2-rAF animation stability, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>`, `content-visibility: hidden`, password bullet masking, MCP `2025-11-25`, and 4-worker session pooling (~3 MB driver RSS vs ~121 MB for `@playwright/mcp`).

## What's new in `0.2.0`

- **Lightweight test runner:** `bloodwright test ./tests --workers 2` runs a subset of Playwright specs over direct CDP without loading Playwright. It supports the `page` fixture, CSS and basic role/text locators, hooks, and `test.use({ viewport, baseURL })`; use `playwright test` with the adapter for configs, projects, custom fixtures, and the full API. See the [lightweight runner](packages/bloodwright/README.md#lightweight-runner).
- **CDP pipe for direct launches:** On Linux and macOS, `launchDirect()` talks to a local browser over a private CDP pipe (fd 3/4) instead of a WebSocket. Pass `{ transport: 'websocket' }` to opt out; Windows, `cdpUrl`, and `connectDirect()` still use WebSocket.
- **Key presses in direct CDP:** `DirectPage.press` sends correct virtual-key codes for punctuation and non-ASCII characters, and `pressSequentially` types tabs as `Tab`.
- **Windows daemon:** Claiming and cleaning up the daemon directory retries on `EBUSY`.

## Also in `0.1.0`

`0.1.0` is the first stable release on npm and PyPI. It hardens what the `0.1.0` alphas shipped:

- **Browser lifecycle:** On Linux and macOS, closing a browser that Bloodwright started itself (direct CDP, Blood Browser, or a startup page) stops its whole process group. On both, the CLI daemon removes Chromium profiles left by a daemon that crashed or was killed. A CLI command that times out no longer ends its session.
- **MCP server:** Tool arguments are validated, navigation is limited to HTTP(S) and `about:blank` by default, screenshots stay inside an output directory, and request size, batch size, and concurrency are capped. See [MCP server](docs/AGENTS.md#mcp-server).
- **Browser environment:** The JS and Python launchers strip inherited environment variables with secret-like names, such as API keys and tokens, before starting a browser.
- **Windows daemon:** The daemon restricts its runtime directory and token file to your account. See the [security policy](SECURITY.md#local-daemon-and-cdp).
- **Docs:** [WebDriver BiDi browsers](docs/MIGRATION.md#webdriver-bidi-browsers) through the stock `firefox` export, [bot detection and user agents](docs/MIGRATION.md#bot-detection-and-user-agents), and private and committed memory in the [benchmark harness](#linux-memory-metric-matters).

### Also in alpha.4

- **Playwright is optional in JS/TS:** Direct CDP, the CLI, and MCP run without Playwright. Install `playwright` for the drop-in adapter or `@playwright/test` for the runner adapter.
- **Shorter ARIA snapshots:** CLI and MCP snapshots omit text that repeats its parent's accessible name.
- **Local Chromium uses Playwright's pipe:** The JS and Python Playwright adapters launch local Chromium-family browsers through Playwright's pipe for most managed launches, while Blood Browser and remote CDP connections still use WebSockets. See the [migration guide](docs/MIGRATION.md).

### Also in alpha.3

- **Lower memory on Chrome and Chromium:** Managed launches disable the back/forward cache and the preloaded omnibox popup in low-memory mode. On Linux they also run the network service in the browser process. See the [benchmarks](#benchmarks) and [launch options](docs/MIGRATION.md#swap-the-import).
- **Opt-in audio and video:** On managed Chrome/Chromium launches, set `autoplay: true` (Python: `autoplay=True`) to allow media to play without a user gesture. Set `muteAudio: true` (Python: `mute_audio=True`) to silence output without stopping playback. Both are off by default. See [audio and video](docs/MIGRATION.md#audio-and-video) for examples.

### Also in alpha.2

- **Playwright Test:** Swap your import to [`bloodwright-core/test`](packages/bloodwright/README.md#playwright-test) to keep the `@playwright/test` runner and use Bloodwright's Chromium fixture. Firefox and WebKit stay on stock Playwright.
- **JS/TS launch options:** Managed launches now support [`slowMo`, `channel`, `chromiumSandbox`, `ignoreDefaultArgs`, `proxy`, and `downloadsPath`](packages/bloodwright/README.md#launch-options).
- **Stateful CLI and MCP:** A local daemon keeps named sessions across CLI invocations. Use `bloodwright snapshot --diff` or set `diff: true` on the stdio MCP server's snapshot tool to return only ARIA changes since the previous snapshot of that tab. See the [agent setup guide](docs/AGENTS.md) and [CLI/MCP benchmark](benchmarks/README.md#stateful-cli-and-mcp-comparison).
- **Context parity ([#17](https://github.com/raihankhan-rk/bloodwright/issues/17)):** Managed launches without a startup page hide the implicit CDP context from `browser.contexts()` in JS/TS and `browser.contexts` in Python, matching stock Playwright. Attaching to an existing browser still exposes its contexts.

## How it works

![Playwright JS/TS, Python sync/async, or direct CDP → Bloodwright launcher or attach → the CDP browser you choose](docs/assets/architecture.png)

**Pair it with Blood Browser.** [Blood Browser](https://github.com/context-dot-dev/blood-browser) is the optional lightweight browser engine; Bloodwright is the browser-agnostic launcher and adapter. In the synthetic [benchmarks](benchmarks/README.md) it used the least memory, but it does not run every app yet: Blood Browser `0.1.12` refuses a page's 1,025th ES module, which breaks large unbundled apps such as Vite dev servers (see [limitations](#where-bloodwright-loses)). You can point the same automation code at Chrome, Chromium, or another CDP browser without switching APIs. Compatibility still depends on what the browser implements in CDP and on the web platform.

**Keep Playwright or go direct.** The drop-in adapter reuses Playwright over CDP. For supported workflows, a one-line import change keeps your existing APIs, locators, auto-waiting, assertions, and `@playwright/test` suites instead of making you rewrite them for another tool. When you only need protocol commands, use `bloodwright-core/direct` in JS/TS or `connect_direct` and `launch_direct` from `bloodwright` in Python (no `[playwright]` extra). Direct CDP gives you protocol-level control without running the Playwright driver.

- **Auto-detect:** Omit `engine` to prefer Blood Browser when installed, then fall back to Chrome, Chromium, Edge, or Brave. Set `engine: 'chromium'` when you compare against stock Playwright so both runs use a Chromium-family browser.
- **Launch a specific binary:** Set `executablePath` / `executable_path`. Local Chromium-family launches use low-memory flags by default.
- **Attach to a running browser:** Pass `cdpUrl` / `cdp_url` to connect without launching anything.
- **WebDriver BiDi browsers:** The re-exported `firefox` is stock Playwright, so it can launch browsers that speak [WebDriver BiDi](https://w3c.github.io/webdriver-bidi/), such as [Hemoglobin](https://github.com/G-man3207/Hemoglobin), with `channel: 'moz-firefox'` and `executablePath`. See [BiDi browsers](docs/MIGRATION.md#webdriver-bidi-browsers).

The [migration guide](docs/MIGRATION.md) also covers Python async, stock Java and .NET clients, and raw CDP without the Playwright driver.

## Benchmarks

### Native Blood + C Driver (`v0.3.0`) — Real-World MCP & CLI Benchmarks

All arms run the **exact same `chrome-headless-shell` binary**, strict `waitUntil: 'load'`, verified server POSTs, and 3 alternating runs per task (`benchmarks/real-tasks-bench.mjs`). Raw JSON results are in [`benchmarks/results-linux-v0.3.0.json`](benchmarks/results-linux-v0.3.0.json) and [`benchmarks/results-windows-v0.3.0.json`](benchmarks/results-windows-v0.3.0.json).

**Linux x86_64 (`chrome-headless-shell 158.0.8127.88`, median ms — lower is better):**

| Task | `@playwright/mcp` | `playwright-api` (direct) | `upstream-cli` | `upstream-mcp` | **`v0.3.0 native-cli`** | **`v0.3.0 native-mcp`** | Speedup vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,880.3 ms | 318.9 ms | 915.8 ms | 274.0 ms | 263.1 ms | **236.4 ms** | **12.2×** |
| E-commerce Cart | 4,107.0 ms | 345.4 ms | 1,205.9 ms | 309.6 ms | 306.2 ms | **274.3 ms** | **15.0×** |
| Settings Wizard | 3,940.9 ms | 345.1 ms | 1,062.5 ms | 306.4 ms | **307.3 ms** | 344.1 ms | **11.5×** |
| 200-Row SPA + 50-Char Type + Eval | 4,417.3 ms | 462.4 ms | 1,270.5 ms | 608.2 ms | **332.5 ms** | 364.2 ms | **12.1×** |
| 500-Row Table + 100-Char Type + Eval | 5,095.3 ms | 756.1 ms | 1,689.9 ms | 1,077.0 ms | 464.2 ms | **448.8 ms** | **11.4×** |
| Warm 24-Step Multi-Page Workflow | 12,814.2 ms | 1,141.1 ms | 3,539.6 ms | 868.9 ms | 908.8 ms | **824.4 ms** | **15.5×** |
| Shadow DOM + Iframe + Sticky + Date/Color | 3,428.2 ms | 338.8 ms | — | — | 236.9 ms | **226.3 ms** | **15.1×** |
| Slow-Asset Site (2.2 s tracker) | 4,454.4 ms | 2,392.6 ms | 2,743.2 ms | 2,429.3 ms | **2,388.6 ms** | 2,393.5 ms | **1.9×** |

**Windows 11 (`chrome-headless-shell 159.0.8154.112`, median ms — lower is better):**

| Task | `@playwright/mcp` | `playwright-api` (direct) | `upstream-cli` | `upstream-mcp` | **`v0.3.0 native-cli`** | **`v0.3.0 native-mcp`** | Speedup vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,746.1 ms | 267.0 ms | 1,951.5 ms | 328.9 ms | 414.8 ms | **262.1 ms** | **10.5×** |
| E-commerce Cart | 3,795.4 ms | 319.4 ms | 2,680.8 ms | 342.5 ms | 620.6 ms | **337.2 ms** | **11.3×** |
| Settings Wizard | 3,823.0 ms | 322.4 ms | 2,248.8 ms | 375.5 ms | 505.3 ms | **320.4 ms** | **11.9×** |
| 200-Row SPA + 50-Char Type + Eval | 4,025.4 ms | 373.3 ms | 2,366.8 ms | 509.7 ms | 501.4 ms | **297.5 ms** | **13.5×** |
| 500-Row Table + 100-Char Type + Eval | 4,460.2 ms | 518.5 ms | 2,641.5 ms | 864.6 ms | 553.3 ms | **379.1 ms** | **11.8×** |
| Warm 24-Step Multi-Page Workflow | 12,226.2 ms | 901.8 ms | 4,974.9 ms | 786.6 ms | 1,495.3 ms | **787.9 ms** | **15.5×** |
| Shadow DOM + Iframe + Sticky + Date/Color | 3,293.3 ms | 313.2 ms | — | — | 413.8 ms | **270.4 ms** | **12.2×** |
| Slow-Asset Site (2.2 s tracker) | 4,354.6 ms | 2,408.4 ms | 3,703.2 ms | 2,495.8 ms | 2,506.5 ms | **2,441.5 ms** | **1.8×** |

**MCP Driver Memory Footprint (Linux `VmRSS`, excluding Chrome):**
- `@playwright/mcp` (Node.js): `121.0 MB`
- Upstream `bloodwright mcp` (Node.js): `50.7 MB`
- **Native `bloodwright mcp` (Blood + C)**: **`2.96 MB`** (**40.9× less driver RAM** than `@playwright/mcp`)

---

**With `0.2.0`, the `bloodwright test` runner ran an 80-spec suite with 4 workers in 4.93 s and 723 MiB PSS on Chrome 156: 3.45x faster and 43% less memory than `Thimorrow/bloodwright`, and 3.19x faster and 52% less memory than stock Playwright `1.66.1`.** On the same stock Chrome or Chromium binary, the JS/TS direct CDP path was also faster and used less memory than stock Playwright in all three Linux library workloads. The default Playwright-compatible adapter used **8–17% less memory** across those rows (16–17% on Chrome, 8–12% on Chromium), but it was faster in some workloads and slower in others.

### Test runner: `bloodwright test` (`0.2.0`)

![bloodwright test 0.2.0: 80 specs with 4 workers in 4.93 s and 723 MiB PSS, vs. 8.56 s / 1,409 MiB for the Bloodwright adapter, 15.74 s / 1,519 MiB for Playwright 1.66.1, and 17.00 s / 1,279 MiB for Thimorrow/bloodwright](docs/assets/benchmarks.png)

Each runner ran the same Playwright specs against the same Chrome for Testing `156.0.8078.47` binary, headless with the sandbox on, with Node `25.9.0` on a 4-CPU Linux x64 VM. Bloodwright ran from the `main` checkout that shipped as `0.2.0` ([#40](https://github.com/raihankhan-rk/bloodwright/pull/40)), against `Thimorrow/bloodwright` at `30c57ba` and Playwright `1.66.1`. Each cell shows the median of five alternating runs: wall time / total process-tree PSS (browser plus Node). All 60 trials passed. The Bloodwright adapter row runs the specs through `@playwright/test` with `bloodwright-core/test`.

| Workload | `bloodwright test` | Bloodwright adapter | Stock Playwright `1.66.1` | `Thimorrow/bloodwright` |
| --- | ---: | ---: | ---: | ---: |
| 6 specs, 1 worker | **756 ms / 248 MiB** | 2,019 ms / 460 MiB | 2,296 ms / 518 MiB | 1,980 ms / 439 MiB |
| 6 specs, 2 workers | **776 ms / 432 MiB** | 1,642 ms / 659 MiB | 2,106 ms / 767 MiB | 1,874 ms / 732 MiB |
| 80 specs, 4 workers | **4.93 s / 723 MiB** | 8.56 s / 1,409 MiB | 15.74 s / 1,519 MiB | 17.00 s / 1,279 MiB |

`bloodwright test` supports a subset of Playwright Test (see the [lightweight runner](packages/bloodwright/README.md#lightweight-runner)); suites that need configs, projects, or custom fixtures still run through the adapter.

### Linux: Chrome 156 and Chromium 161

The [PR #20 results](https://github.com/raihankhan-rk/bloodwright/pull/20) are from the source checkout with the launcher changes shipped in `0.1.0-alpha.3`, before the package version was bumped from `0.1.0-alpha.2`. Each cell shows median elapsed time in ms / browser-plus-Node memory in MiB PSS, from nine runs. PSS apportions shared memory across processes. Memory is steady PSS except where marked as peak.

| Browser | Workload | Stock Playwright `1.66.1` | `bloodwright-core` adapter | `bloodwright-core/direct` |
| --- | --- | ---: | ---: | ---: |
| Chrome for Testing `156.0.8078.47` | Blank tab | 409.3 / 308.6 | 412.7 / 260.5 | 176.3 / 203.6 |
| Chrome for Testing `156.0.8078.47` | SPA navigation | 71.1 / 341.3 | 48.0 / 282.4 | 39.8 / 221.5 |
| Chrome for Testing `156.0.8078.47` | Computer-use loop | 232.3 / 349.2 | 234.9 / 291.9 | 142.7 / 221.8 |
| Playwright Chromium `161.0.8219.4` | Blank tab | 400.7 / 408.6 | 396.7 / 360.5 | 165.6 / 301.8 |
| Playwright Chromium `161.0.8219.4` | SPA navigation (peak PSS) | 42.5 / 424.5 | 56.3 / 389.6 | 37.7 / 323.1 |
| Playwright Chromium `161.0.8219.4` | Computer-use loop (peak PSS) | 206.3 / 435.5 | 233.8 / 397.4 | 195.0 / 325.9 |

### Linux: memory metric matters

Multi-process Chrome looks much bigger in summed RSS than in PSS, because RSS counts each shared page once per process. The computer-use loop below shows every metric the [harness](benchmarks/README.md) reports, as five-run peak medians in MiB for browser plus Node. It ran from the `0.1.0-alpha.4` source checkout with Playwright `1.66.1`, Chrome for Testing `156.0.8078.47` and Blood Browser `0.1.12` on a 4-CPU, 16 GiB Linux VM.

| Configuration | PSS | RSS | Private | Committed |
| --- | ---: | ---: | ---: | ---: |
| Stock Playwright + Chrome | 347.8 | 1,064.2 | 205.0 | 3,160.0 |
| `bloodwright-core` adapter + Chrome | 284.7 | 809.9 | 160.1 | 2,344.2 |
| `bloodwright-core/direct` + Chrome | 224.2 | 746.0 | 97.5 | 2,266.2 |
| `bloodwright-core` adapter + Blood Browser | 136.9 | 183.6 | 104.1 | 293.6 |
| `bloodwright-core/direct` + Blood Browser | 66.5 | 99.8 | 40.5 | 167.2 |

Against stock Playwright + Chrome, the adapter with Blood Browser used 2.5x less PSS but 5.8x less RSS. Committed is Linux's private writable address space, an analog of Windows commit charge rather than the same counter; Blood Browser's Windows build may allocate differently, so check commit on Windows separately.

### macOS: headless stock browser

A separate headless stock Chrome/Chromium comparison reported wins in **5 of 5 runs** for `bloodwright-core/direct` versus stock Playwright: **1.41 s vs. 1.82 s** and **783 vs. 1,040 MiB RSS** (direct vs. stock). PR #20 does not specify the macOS browser build or package versions. RSS counts shared memory differently from Linux PSS, so don't compare the memory totals across these benchmarks.

These are end-to-end comparisons, not driver-only measurements: Playwright's default launch flags differ from Bloodwright's low-memory defaults. Results depend on the browser build, workload, and host. Benchmarks that pair Bloodwright with Blood Browser change both the browser and the automation setup; they don't predict gains on stock Chrome. See the [benchmark harness](benchmarks/README.md) for workloads and measurement details.

<a id="where-bloodwright-loses"></a>

## Limitations and caveats

The default adapter still uses Playwright's driver. It launches local Chrome and Chromium through Playwright's own pipe transport with Bloodwright's flags, and attaches over CDP for Blood Browser, `cdpUrl`, and startup pages. It is not the direct CDP path, and a memory win does not guarantee a speedup. Stick with stock Playwright if you need its native protocol or don't need Bloodwright's browser selection and launch controls.

- **Launch options:** Managed `chromium.launch` rejects Playwright options it does not handle, such as `firefoxUserPrefs` or `tracesDir`. The Python package does not support `downloads_path` or `proxy`.
- **Blood Browser compatibility:** Blood Browser `0.1.12` loads at most 1,024 ES modules per page and stops at an import depth of 192. Apps served unbundled, such as a Vite dev server, can exceed that: lazy routes then fail with `Failed to fetch dynamically imported module` and the tests time out. Run such suites on Chrome or Chromium, or against a production build. Its web-platform and CDP coverage is still incomplete; check your suite before you compare timings.
- **Real test suites:** The adapter keeps Playwright's driver and test runner, so on stock Chromium expect a suite to take about as long as stock Playwright; only the [`bloodwright test` runner](#test-runner-bloodwright-test-020) skips Playwright. On a 4-CPU Linux VM with 2 workers and the same Chromium headless shell `160.0.8195.19`, 32 motion and UI specs from an open-source Vite app took a median of 130.5 s with stock Playwright `1.66.0` and 119.8 s with the adapter over two alternating runs, all passing. Measure your own suite with the [suite benchmark](benchmarks/README.md#real-playwright-test-suites).
- **Low-memory tradeoffs:** The defaults change browser behavior, including disabling the back/forward cache. Use `lowMemory: false` / `low_memory=False` if your tests depend on behavior changed by those flags.
- **Media and codecs:** `autoplay` and `muteAudio` / `mute_audio` apply only when Bloodwright launches a Chromium-family browser, not when it attaches to an existing CDP endpoint. Codec availability depends on the browser build. Blood Browser ignores these options; its media playback and codec support depend on the upstream browser.
- **Agent CLI and MCP server:** The CLI daemon and the stdio MCP server run in their own process. On a short scripted task, that adds startup time and memory compared with calling stock Playwright in-process. The [CLI/MCP benchmark](benchmarks/README.md#stateful-cli-and-mcp-comparison) compares them with other agent tools, such as `@playwright/mcp`. Diff snapshots shrink output only between snapshots of the same page. After a navigation, the next snapshot is a full snapshot with new refs.
- **Bot detection:** Bloodwright does not hide automation. On Chromium it sends the same `HeadlessChrome` user agent and `navigator.webdriver` value as stock Playwright. Blood Browser's user agent ends in `blood-browser/0.1`, so sites can identify it. See [bot detection and user agents](docs/MIGRATION.md#bot-detection-and-user-agents).
- **Persistent contexts and other engines:** `launchPersistentContext` (`launch_persistent_context` in Python), Firefox, WebKit, and WebDriver BiDi browsers still use stock Playwright. Bloodwright's launcher, direct client, CLI, and MCP server speak CDP only.
- **Platforms:** CI runs the JS/TS and Python test suites, the parity eval, and a benchmark smoke test on Linux with Chrome, and the CLI daemon tests on Windows. macOS has no CI job. In Python, a managed browser exits with its launching process only where `bash` is available (Linux and macOS).
- **Protocol fidelity:** CDP attachment (Blood Browser, `cdpUrl`) is slower on busy pages and has lower fidelity than Playwright's native protocol. Bloodwright does not ship a Playwright-protocol server, and a CDP URL is not a Playwright Test `connect` endpoint.
- **Direct CDP:** You get protocol commands, not Playwright locators, auto-waiting, or assertions.

See the [compatibility limits](docs/MIGRATION.md#compatibility-limits) and [parity roadmap](docs/ARCHITECTURE.md).

## Contribute

Start with [CONTRIBUTING.md](CONTRIBUTING.md) and our [Code of Conduct](CODE_OF_CONDUCT.md). Bloodwright is licensed under [Apache 2.0](LICENSE).

## Agent Skill and MCP server

Add the Agent Skill with `npx skills add raihankhan-rk/bloodwright --skill bloodwright`. See [using Bloodwright with agents](docs/AGENTS.md) for MCP server setup.
