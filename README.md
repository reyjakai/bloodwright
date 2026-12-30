<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.9.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.9.0"><img alt="Release: v0.9.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: 1.34 MB Blood + C" src="https://img.shields.io/badge/binary-1.34%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.70 MB idle / 3.27 MB active" src="https://img.shields.io/badge/driver%20RAM-3.27%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>#1 across Windows, Linux, Official Playwright TodoMVC &amp; Parallel CLI Daemons. 40 parallel E2E tests in 0.74 s on Windows (5.11&times; faster than Playwright Test, &minus;41% RAM) and 1.05 s on Linux (3.98&times; faster, &minus;42% RAM). 5 parallel Chrome 161 reads on 1 daemon in 807 ms (1.84&times; faster &amp; &minus;38% RSS vs Playwright). Up to 87.9&times; faster than <code>@playwright/mcp</code>. 1.34 MB native binary.</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, 16-worker shared-Chrome CLI daemon, beast-mode parallel E2E runner, and MCP server with full Playwright parity over CDP.
</p>

<p align="center">
  <a href="#install">Install</a> &middot;
  <a href="#benchmarks">Benchmarks</a> &middot;
  <a href="#mcp-setup">MCP Setup</a> &middot;
  <a href="#playwright-parity">Playwright Parity</a> &middot;
  <a href="#build-from-source">Build from Source</a> &middot;
  <a href="#js--python-sdks">JS &amp; Python SDKs</a> &middot;
  <a href="docs/ARCHITECTURE.md">Architecture</a>
</p>

---

## Why Bloodwright?

Standard MCP browser servers (`@playwright/mcp`, Node.js wrappers) pay a massive Node.js + Playwright driver + multi-megabyte `Accessibility.getFullAXTree` + 60 Hz double-rAF tax on every single agent step.

**Bloodwright `v0.9.0`** combines a single **1.34 MB standalone native Blood + C executable** (16-worker multi-threaded daemon + shared headless Chromium host pool + 8-worker MCP server) with a **5.11&times; faster beast-mode parallel E2E runner**:

- **16-Worker Multi-Threaded Daemon + `BwSharedBrowserPool`** (`v0.9.0`) — concurrent `--session` CLI calls now run **100% in parallel** on a **single shared headless Chromium host** with isolated in-memory `BrowserContext`s, independent per-session WebSockets, strict per-session FIFO ordering, and atomic cross-slot persistent `--profile` locking. On Chrome 161 (Linux, 10-run median), **5 parallel reads on 1 daemon** drop from `2,731 ms` (`v0.8.0`) to **`807 ms`** (**3.38&times; faster than `v0.8.0`**, **1.84&times; faster than Playwright**, and **&minus;37.7% less peak RSS**: `1,269 MiB` vs Playwright's `2,035 MiB`).
- **5.11&times; Faster Beast-Mode Parallel E2E Runner (`bloodwright test --workers 4 --share-browser`)** (`v0.9.0`) — synchronous in-thread `module.registerHooks` loader (zero `worker_thread` boot tax, &minus;150 MiB RAM), persistent isolated-world inspector (`0` `createIsolatedWorld` RTTs after `goto`, zero main-world globals, immune to prototype pollution), smart `:hover` CSS paint-only analysis (with fail-closed protection for un-hovering, CSS Nesting, `@scope`, custom properties, and SVG `visiblePainted`), pipelined `dblclick`, zero-copy `headOffset` raw RFC 6455 `TCP_NODELAY` WebSocket, and fail-closed ping-pong context recycling: **#1 on Windows (`0.74 s` median / `0.72 s` best — 5.11&times; faster than Playwright Test, &minus;41% RAM), Linux (`1.05 s` — 3.98&times; faster, &minus;42% RAM), and Official Microsoft Playwright TodoMVC (`1.70 s` — 2.21&times; faster)**.
- **Zero Node.js runtime** for CLI, daemon, and MCP — starts in **~3 ms** and uses **2.70 MiB idle / 3.27 MiB active RSS** (**37&times; less driver RAM** than `@playwright/mcp`'s `121 MiB`).
- **`docStyleFlags` ARIA Pre-Scan, FNV-1a Hashed Diff & `MutationObserver` `waitPrep`** (`v0.9.0`) — scans stylesheets once per document (handling `var()`, `all`, Shadow DOM, SVG namespaces, and UA-hidden tags cleanly) to skip redundant visibility checks, 64-bit FNV-1a pre-hashed `bw_aria_diff()`, dynamic-`chunkMs` in-page `MutationObserver` `wait`, `CDPScreenshotNewSurface`, and standby `FontCache`/`LayoutNG` warm-up (**`36.6 ms`** Linux Dashboard CRUD, **`39.6 ms`** Windows E-commerce Cart, **`82.9 ms`** 500-Row Enterprise — up to **87.9&times; faster than `@playwright/mcp`**).
- **Native Network Interception (`browser_route` & `blockAssets`), JS Dialogs (`browser_dialog`), File Uploads (`browser_upload`) & Set-of-Mark Screenshots (`annotate: true`)** — **27 MCP tools** total, full cross-origin OOPIF & iframe support (`browser_frames`, unified `@eN` refs, `--frame`), persistent `--profile` sign-in sessions, `config.json`, Windows PowerShell-proof `eval -` / `eval --file`, and hardened Job Object / process-group cleanup.

<p align="center">
  <img src="docs/assets/architecture.png" alt="Inside Bloodwright v0.9.0 — Architecture & Speed Engine (Multi-Threaded Blood + C Daemon/MCP and Beast-Mode Parallel E2E Runner)" width="100%">
</p>

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.9.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.9.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.34 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.9.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.32 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.9.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.9.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.9.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.9.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/bloodwright-v0.9.0-benchmarks.png" alt="Bloodwright v0.9.0 Head-to-Head Benchmarks vs Playwright v1.66.1, Thimorrow/bloodwright ec84778, and raihankhan-rk/bloodwright v0.4.0" width="100%">
</p>

All arms execute the **exact same Chromium binary**, verified DOM state, and alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

**Exact tested versions (Dec 30, 2026):**
- **`reyjakai/bloodwright`**: `v0.9.0` (`ea21941`, Blood `0.0.26` + C native binary `1.34 MB` + 16-worker shared Chrome daemon + beast-mode E2E runner)
- **`raihankhan-rk/bloodwright`**: `v0.4.0` (`07fca3a`, Node.js CDP with PR #64 `browser_batch` & PR #62 runner optimizations)
- **`Thimorrow/bloodwright`**: `main` (`ec84778`, bleeding-edge rebuilt on Blood `0.0.26` with PR #88 faster clicks & PR #89)
- **`Playwright`**: `v1.66.1` (`@playwright/mcp`, `playwright-core`, `@playwright/test`)

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `playwright-api` `v1.66.1` | **`v0.9.0` cold** | **`v0.9.0 --warm`** | **`v0.9.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,586.4 ms | 1,709.0 ms | 138.4 ms* | 457.4 ms | 396.4 ms | 302.0 ms | **68.1 ms** | 69.0 ms |
| E-commerce Cart | 3,479.5 ms | 2,765.0 ms | 176.5 ms* | 284.0 ms | 324.1 ms | 176.8 ms | 40.1 ms | **39.6 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,711.7 ms | 1,486.5 ms | FAILED | 465.2 ms | 406.5 ms | 224.5 ms | 83.0 ms | **82.9 ms** |
| 22-Step Multi-Page Agent Loop | 6,956.2 ms | 5,164.8 ms | FAILED | 391.4 ms | 519.0 ms | 222.8 ms | 98.5 ms | **96.2 ms** |

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.9.0` cold** | **`v0.9.0 --warm`** | **`v0.9.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,423.6 ms | 1,696.0 ms | 113.0 ms* | 170.8 ms | 222.2 ms | 273.1 ms | 119.0 ms | 38.5 ms | **36.6 ms** |
| E-commerce Cart | 3,507.9 ms | 2,845.4 ms | 152.6 ms* | 229.3 ms | 261.9 ms | 316.0 ms | 130.5 ms | 46.9 ms | **44.6 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,992.6 ms | 1,772.9 ms | FAILED | 525.0 ms | 500.6 ms | 458.7 ms | 218.3 ms | 137.3 ms | **117.7 ms** |
| 22-Step Multi-Page Agent Loop | 7,705.5 ms | 5,556.1 ms | FAILED | 394.5 ms | 443.6 ms | 661.7 ms | 204.7 ms | 158.1 ms | **140.2 ms** |

\* *`Thimorrow` `browser_step` skips initial ARIA snapshots on navigation (only observing once at the end) and fails (`action failed`) on both the 500-row Enterprise and 22-step Multi-Page tasks. `reyjakai v0.9.0` beats even `Thimorrow` `browser_step` by up to **4.5&times;** while performing full ARIA snapshots and Playwright actionability checks.*

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs)

| Runner & Tested Version | Passed | Win 11 Time | Win 11 Peak RAM (Chromes) | Linux Time | Linux Peak RAM (Chromes) |
| :--- | :---: | ---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.9.0 --share-browser`** | **40/40** | **0.74 s** (0.72 s best) | **995 MiB (11)** | **1.05 s** | **1,543 MiB (13)** |
| **`reyjakai/bloodwright v0.9.0`** (isolated) | **40/40** | **0.80 s** | 1,417 MiB (20) | **1.19 s** | 2,302 MiB (28) |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 40/40 (Linux) | 20/40 FAIL&dagger; | — | 2.61 s | 1,865 MiB (24) |
| Playwright Test `v1.66.1` (`@playwright/test`) | 40/40 | 3.78 s | 1,674 MiB (16) | 4.18 s | 2,674 MiB (24) |
| `Thimorrow/bloodwright` `ec84778` (std & `--reuse-browser`) | 0/40 FAIL&ddagger; | — | — | — | — |

&dagger; *`raihankhan-rk v0.4.0` hits Windows `EBUSY` reading `DevToolsActivePort` under parallel launches (`20/40`), passing `40/40` on Linux.*
&ddagger; *Thimorrow's runner fails 0/40 in `probe.verifyChecked` (`Error: Element is not attached to the DOM`) when checkbox `onchange` re-renders the list.*

### Suite 3: Full-Chrome 161 CLI & Multi-Session Parallel Daemon (Linux x86_64, 10-run median, fresh process)

| Task (10/10 Pass) | Playwright `v1.66.1` wall (in-proc) | Bloodwright `v0.8.0` | **Bloodwright `v0.9.0`** | Speedup vs PW / v0.8 | Peak RSS: PW / **`v0.9.0`** (PSS) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| Cold start | 1,121.7 ms (554.5) | 407.7 ms | **327.4 ms** | **3.43&times;** / 1.25&times; | 986 / **743 MiB** (278 PSS) |
| Read `example.com` | 1,249.2 ms (656.6) | 467.0 ms | **380.7 ms** | **3.28&times;** / 1.23&times; | 1,087 / **774 MiB** (292 PSS) |
| Read Wikipedia | 1,733.2 ms (1,114.1) | 882.3 ms | **718.7 ms** | **2.41&times;** / 1.23&times; | 1,161 / **887 MiB** (364 PSS) |
| Fill &amp; submit form | 1,219.8 ms (717.0) | 576.7 ms | **514.2 ms** | **2.37&times;** / 1.12&times; | 1,087 / **811 MiB** (309 PSS) |
| Extract 200-row table | 1,014.3 ms (589.7) | 480.0 ms | **513.4 ms** | **1.98&times;** | 1,068 / **805 MiB** (305 PSS) |
| Full-page screenshot | 1,132.6 ms (713.4) | 667.2 ms | **658.9 ms** | **1.72&times;** | 1,202 / **940 MiB** (396 PSS) |
| Wait delayed (500 ms) | 1,727.4 ms (1,309.3) | 946.9 ms | **984.6 ms** | **1.75&times;** | 1,062 / **813 MiB** (310 PSS) |
| **5 parallel reads (1 daemon)** | 1,485.6 ms (1,073.0) | 2,730.9 ms | **807.4 ms** | **1.84&times; / 3.38&times;** | 2,035 / **1,269 MiB (&minus;37.7%)** (375 vs 583 PSS) |

### Suite 4: Official Microsoft Playwright TodoMVC Suite (`microsoft/playwright/examples/todomvc`, 24 TS Specs, `--workers 4`, Win 11, same Chrome 158)

| Runner & Tested Version | Passed | Median Wall Time | vs Official Playwright |
| :--- | :---: | ---: | ---: |
| **`reyjakai/bloodwright v0.9.0 --share-browser`** | **24/24** | **1.70 s** (1.57 s best) | **2.21&times; faster (#1)** |
| **`reyjakai/bloodwright v0.9.0`** (isolated) | **24/24** | **1.88 s** | **2.01&times; faster** |
| Microsoft Playwright Test `v1.66.1` | 24/24 | 3.76 s | 1.00&times; |

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | 116.36 MiB | 121.05 MiB | 1.0&times; |
| `raihankhan-rk/bloodwright` (`node`) | 50.18 MiB | 50.88 MiB | 2.4&times; |
| `Thimorrow/bloodwright` (`form-test`, spawns Chrome eagerly) | 5.07 MiB | 7.04 MiB | 17.2&times; |
| **`reyjakai/bloodwright v0.9.0` (`bloodwright`, Blood + C)** | **2.70 MiB** | **3.27 MiB** | **37.0&times; less RAM** |

---

## MCP Setup

Works out of the box with **GitHub Copilot**, **T3 Code**, **Claude Code**, **Cursor**, and any MCP `2024-11-05` / `2025-03-26` / `2025-11-25` client:

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--warm"]
    }
  }
}
```

For persistent sign-in sessions (e.g., Microsoft 365 / SSO):

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--profile", "work"]
    }
  }
}
```

*(Note: `--warm` is automatically disabled whenever a persistent `--profile` is active.)*

### CLI Quickstart

```sh
bloodwright open https://example.com --profile work --block-assets
bloodwright frames
bloodwright snapshot --interactive
bloodwright screenshot page.png --annotate
bloodwright route add "*analytics*" --abort
bloodwright route add "*/api/user" --status 200 --body '{"ok":true}' --content-type application/json
bloodwright dialog policy --accept --prompt-text "yes"
bloodwright upload "#file-input" ./report.pdf
bloodwright click @e2 --frame WacFrame_Word_0
bloodwright click --force "#covered-btn"
bloodwright click --x 240 --y 180
bloodwright eval - < script.js
bloodwright eval --file script.js
bloodwright console --level error
bloodwright network --errors
bloodwright run workflow.json --json
bloodwright close
```

Optional persistent defaults in `%APPDATA%\bloodwright\config.json` (Windows) or `~/.config/bloodwright/config.json` (Linux/macOS):

```json
{
  "browserPath": "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
  "profile": "work",
  "engine": "chromium",
  "timeout": 15000
}
```

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all **27 MCP tools**, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_PROFILE`, `BLOODWRIGHT_CONFIG`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**77/77** Linux core tests + **5/5** `optional-playwright`, **74/74** Windows `chrome-headless-shell` tests, **10/10** full Chrome 161 CLI tasks, **24/24** Official Microsoft Playwright TodoMVC TypeScript specs, **19/19** strict Playwright parity evals, **6/6** GitHub Actions CI jobs, and unanimous **PASS (0 Critical, 0 Major, 0 Minor)** from two independent systems-safety & parity auditors):

- **Network Interception, Dialogs & File Uploads**: Native `browser_route` / `page.route()` + `unroute()` (Playwright glob semantics, LIFO ordering, `abort`/`fulfill`/`fallback`, `Uint8Array` binary bodies, `blockAssets`, OOPIF support), `browser_dialog` / `page.on('dialog', ...)` (`alert`/`confirm`/`prompt`/`beforeunload`, `events.once(page, 'dialog')` deferred accept), and `browser_upload` / `locator.setInputFiles()` across Shadow DOM and OOPIFs.
- **Cross-Origin Frames & OOPIFs**: Unified snapshot & `@eN` refs across site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes, `frames`/`browser_frames`, `--frame` targeting by index/ID/name/URL/selector, and scrolled document-coordinate hit verification with host-overlay auto-wait.
- **Selectors**: CSS, `role=` / `internal:role=` (name, regex, `disabled`, `checked`, `pressed`, `expanded`, `selected`, `level`, `include-hidden`, explicit-role override checks), `text=`, `:has-text()`, `:visible`, `data-testid=`, `xpath=`, `nth=`, `>>` chaining, `internal:control=enter-frame`, Shadow DOM descendant & `>` child combinators.
- **Actionability**: Auto-wait (`attached` / `visible` / `enabled`), zero-rAF verified static click fast path backed by a zero-global CSPRNG main-world motion tracker with automatic fail-closed 2-rAF stability verification on `@keyframes`, CSS `transition`, `rAF`, `setInterval`, chained `setTimeout`, scroll, font loading, or cross-origin OOPIFs (`0%` premature clicks), deep shadow-piercing hit tests, named overlay blocker reporting, `--force` / `(x, y)` pointer actions, and sticky-header & parent-over-iframe obscuration checks.
- **ARIA Snapshots & Set-of-Mark**: Isolated-world traversal with composed `<slot>` projection & fallback, `display: contents`, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>` exception, `content-visibility: hidden`, Shadow DOM `accName` scoping (`el.labels`), presentational role conflict resolution, password bullet masking, line-level `--diff`, and Set-of-Mark annotated screenshots (`annotate: true`).
- **Input & Security Hygiene**: Trusted `Input.dispatchMouseEvent` / `Input.dispatchKeyEvent` / `Input.insertText` (chords like `Control++`, `Numpad0`, `\t`, `\n`, emoji), `date`/`time`/`color`/`range`/`number`/`contenteditable`, zero leaked globals in main world, URL allowlist (`http`/`https`/`about:blank`), screenshot/upload directory containment with regular-file & Windows DOS device checks, untrusted MCP `profile` arg rejection, persistent-profile symlink/reparse & `SingletonLock` guards, 1 MiB line cap, 32-item batch cap, 16 in-flight cap, stripped secret-like env vars, strict private ACLs / `0700` Unix sockets, and 0 orphaned browsers or leaked profiles under concurrent stress.

---

## Build from Source

Requires the [Blood toolchain](https://github.com/blood-lang/blood) (`v0.0.26+`) and a C compiler (`clang` / `gcc`):

```sh
git clone https://github.com/reyjakai/bloodwright.git
cd bloodwright/driver
blood check
blood test
blood build bloodwright.main --release --opt=3 --lto=thin -o bloodwright
```

Run the full test & Playwright parity suites:

```sh
cd ../packages/bloodwright
npm ci --ignore-scripts
npm test
cd ../..
node evals/parity/run.mjs --engine chromium --strict
```

---

## JS & Python SDKs

This repository also includes the JS/TS (`packages/bloodwright`) and Python (`python/`) Playwright adapter and direct CDP SDKs from upstream:

- **JS/TS**: `packages/bloodwright` (`chromium`, `bloodwright-core/direct`, `bloodwright-core/test`, and the `bloodwright test` runner) — see [`packages/bloodwright/README.md`](packages/bloodwright/README.md).
- **Python**: `python/` (`sync_playwright`, `async_playwright`, `launch_direct`, `connect_direct`) — see [`python/README.md`](python/README.md) and [`docs/MIGRATION.md`](docs/MIGRATION.md).

---

## Security & Limitations

- Blood Browser is optional and uses an unaudited TLS implementation without an OS security sandbox — use Chromium/Chrome/Edge/Brave (`--engine chromium`) for untrusted sites or credentials. See [`SECURITY.md`](SECURITY.md).
- `browser_eval` runs in the active page context by design; run `bloodwright mcp` only for trusted local clients.
- See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) and [`docs/MIGRATION.md`](docs/MIGRATION.md) for architecture details and compatibility notes.

## Upstream Attribution & License

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, zero-rAF motion tracker, isolated-world ARIA snapshotter, cross-origin OOPIF engine, native route/dialog/upload & Set-of-Mark screenshots, persistent profiles, syscall batching, and Windows OVERLAPPED IPC. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
