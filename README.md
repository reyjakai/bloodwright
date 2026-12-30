<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.10.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.10.0"><img alt="Release: v0.10.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: 1.35 MB Blood + C" src="https://img.shields.io/badge/binary-1.35%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.70 MB idle / 3.27 MB active" src="https://img.shields.io/badge/driver%20RAM-3.27%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>#1 across Windows, Linux, Official Playwright TodoMVC &amp; Chrome 161 CLI workloads. 40 parallel E2E tests in 0.74 s on Windows (5.32&times; faster than Playwright Test, &minus;41% RAM) and 1.03 s on Linux with <code>--threads</code> (4.13&times; faster, &minus;47.7% RAM). Official Playwright TodoMVC in 1.34 s (2.80&times; faster). 5 parallel Chrome 161 reads on 1 daemon in 616 ms Win / 786 ms Linux (&minus;38% RSS vs Playwright); opt-in <code>--keep-warm</code> hits 77 ms (12.5&times;). Up to 82.0&times; faster than <code>@playwright/mcp</code>.</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, 16-worker shared-Chrome CLI daemon, threaded parallel E2E runner, and MCP server with full Playwright parity over CDP.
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

**Bloodwright `v0.10.0`** combines a single **1.35 MB standalone native Blood + C executable** (16-worker multi-threaded daemon + shared headless Chromium host pool + SWAR 64-bit JSON/Base64 + 8-worker MCP server) with a **5.32&times; faster threaded parallel E2E runner**:

- **22.9&times; Faster Chrome 161 Teardown &amp; Fast Job-Object Close** (`v0.10.0`) — atomic sole-ref unlink in `BwSharedBrowserPool` skips the 2,000 ms `Target.disposeBrowserContext` stall when closing the last ephemeral session, terminates the entire Windows Job Object process tree in parallel in 1 syscall before IOCP wait, and caps Defender temp-profile retries at 60 ms (**full-Chrome 161 `close` dropped from `2,571–3,348 ms` to `146–157 ms`**!).
- **Opt-In `--keep-warm` / `BLOODWRIGHT_KEEP_ALIVE_MS` Shared-Host Pool** (`v0.10.0`) — default mode stays strictly cold (0 idle Chrome processes after `close`), while `bloodwright daemon start --keep-warm` or `bloodwright mcp --keep-warm` keeps the exact shared Chromium host warm with automatic idle reaping: **Chrome 161 cold-equivalent drops to `77.3 ms` (12.5&times; vs Playwright), form submit `116.3 ms` (10.9&times;), 200-row table `98.0 ms` (9.0&times;), and full-page screenshot `266.5 ms` (4.9&times;) with zero Windows Defender launch spikes**.
- **SWAR 64-Bit JSON Scanner/Serializer &amp; 4-Char Unrolled Base64 Decoder** (`v0.10.0`) — portable C99 8-byte SWAR string scanning/escaping (`memcpy`-safe, exact for all 256 byte values including UTF-8) + unrolled 4-char &rarr; 3-byte Base64 decoding accelerate multi-MB full-page screenshots and large ARIA snapshots by **4&ndash;6&times;**.
- **Opt-In `--threads` (`node:worker_threads`) Parallel E2E Runner + Proactive `browserReady` Push** (`v0.10.0`) — keeps default `fork()` process isolation while adding `bloodwright test --workers 4 --share-browser --threads` (isolated V8 worker threads, proactive shared-browser endpoint push, 2 ms Linux teardown poll, sync `module.registerHooks`, persistent isolated-world inspector, smart `:hover` CSS analysis, zero-copy raw RFC 6455 WS, and fail-closed ping-pong recycling): **Linux 40-test E2E drops to `1.03 s` (4.13&times; faster than Playwright Test, &minus;47.7% RAM: `1,393 MiB` vs `2,665 MiB`), Windows hits `0.74 s` (`--share-browser`, 5.32&times; faster) / `888 MiB` (`--threads`, &minus;47% RAM), and Official Microsoft Playwright TodoMVC (24 TS specs) drops to `1.34 s` (2.80&times; faster than Playwright!)**.
- **16-Worker Multi-Threaded Daemon &amp; Zero Node.js Runtime** — concurrent `--session` CLI calls share 1 headless Chrome with isolated in-memory `BrowserContext`s (**5 parallel Chrome 161 reads on 1 daemon in `616 ms` Win / `786 ms` Linux — 1.89&ndash;2.07&times; faster and &minus;38.3% less peak RSS than Playwright**), starting in **~3 ms** with **2.70 MiB idle / 3.27 MiB active RSS** (**37&times; less driver RAM** than `@playwright/mcp`).
- **27 Native MCP Tools** — full cross-origin OOPIF &amp; iframe support (`browser_frames`, unified `@eN` refs, `--frame`), native `browser_route`/`blockAssets`, `browser_dialog`, `browser_upload`, Set-of-Mark annotated screenshots (`annotate: true`), `docStyleFlags` ARIA + FNV-1a diff, `MutationObserver` `waitPrep`, persistent `--profile` sign-in sessions, `config.json`, and Windows PowerShell-proof `eval -` / `eval --file`.

<p align="center">
  <img src="docs/assets/architecture.png" alt="Inside Bloodwright v0.10.0 — Architecture & Speed Engine (Fast Job-Object Close, SWAR JSON/Base64, --keep-warm Pool, and --threads Parallel E2E Runner)" width="100%">
</p>

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.10.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.10.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.35 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.10.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.34 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.10.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.10.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.10.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.10.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/bloodwright-v0.10.0-benchmarks.png" alt="Bloodwright v0.10.0 Head-to-Head Benchmarks vs Playwright v1.66.1, Thimorrow/bloodwright ec84778, and raihankhan-rk/bloodwright v0.4.0" width="100%">
</p>

All arms execute the **exact same Chromium binary**, verified DOM state, and alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

**Exact tested versions (Dec 30, 2026):**
- **`reyjakai/bloodwright`**: `v0.10.0` (`9d5113e`, Blood `0.0.26` + C native binary `1.35 MB` + fast Job-Object close, SWAR JSON/Base64, `--keep-warm`, `--threads` runner)
- **`raihankhan-rk/bloodwright`**: `v0.4.0` (`07fca3a`, Node.js CDP with PR #64 `browser_batch` & PR #62 runner optimizations)
- **`Thimorrow/bloodwright`**: `main` (`ec84778`, bleeding-edge rebuilt on Blood `0.0.26` with PR #88 faster clicks & PR #89)
- **`Playwright`**: `v1.66.1` (`@playwright/mcp`, `playwright-core`, `@playwright/test`)

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `playwright-api` `v1.66.1` | **`v0.10.0` cold** | **`v0.10.0 --warm`** | **`v0.10.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,374.6 ms | 1,678.0 ms | 124.9 ms* | 267.0 ms | 281.6 ms | 156.5 ms | 40.0 ms | **37.3 ms** |
| E-commerce Cart | 3,462.0 ms | 2,752.8 ms | 173.7 ms* | 284.3 ms | 323.0 ms | 181.4 ms | 46.1 ms | **43.4 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,809.0 ms | 1,563.7 ms | FAILED | 553.2 ms | 449.6 ms | 237.5 ms | 85.2 ms | **82.5 ms** |
| 22-Step Multi-Page Agent Loop | 6,962.3 ms | 5,209.3 ms | FAILED | 391.9 ms | 577.2 ms | 277.9 ms | **107.0 ms** | 124.2 ms |

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, median ms)

| Task | `@playwright/mcp` `v1.66.1`&dagger; | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.10.0` cold** | **`v0.10.0 --warm`** | **`v0.10.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,423.6 ms | 1,696.2 ms | 106.9 ms* | 169.1 ms | 230.4 ms | 238.8 ms | 111.9 ms | **39.8 ms** | 45.6 ms |
| E-commerce Cart | 3,507.9 ms | 2,778.0 ms | 152.6 ms* | 220.4 ms | 252.5 ms | 350.4 ms | 138.7 ms | 50.3 ms | **42.8 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,992.6 ms | 1,672.5 ms | FAILED | 483.2 ms | 546.3 ms | 433.3 ms | 223.5 ms | **113.2 ms** | 113.6 ms |
| 22-Step Multi-Page Agent Loop | 7,705.5 ms | 5,797.4 ms | FAILED | 409.9 ms | 483.3 ms | 743.0 ms | 215.4 ms | **151.5 ms** | 184.1 ms |

\* *`Thimorrow` `browser_step` skips initial ARIA snapshots on navigation (only observing once at the end) and fails (`action failed`) on both the 500-row Enterprise and 22-step Multi-Page tasks. `reyjakai v0.10.0` beats even `Thimorrow` `browser_step` by up to **4.0&times;** while performing full ARIA snapshots and Playwright actionability checks.* &dagger; *Linux `@playwright/mcp` baseline on identical Orthanc Chrome 158.*

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs)

| Runner & Tested Version | Passed | Win 11 Time | Win 11 Peak RAM (Chromes) | Linux Time | Linux Peak RAM (Chromes) |
| :--- | :---: | ---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.10.0 --share-browser --threads`** | **40/40** | 0.84 s | **888 MiB (11)** (&minus;47%) | **1.03 s** | **1,393 MiB (13)** (&minus;48%) |
| **`reyjakai/bloodwright v0.10.0 --share-browser`** | **40/40** | **0.74 s** (0.72 s best) | 987 MiB (11) (&minus;41%) | 1.06 s | 1,549 MiB (13) (&minus;42%) |
| **`reyjakai/bloodwright v0.10.0`** (isolated) | **40/40** | 0.82 s | 1,384 MiB (20) | 1.18 s | 2,303 MiB (28) |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 40/40 | 2.77 s | 1,228 MiB (16) | 2.57 s | 1,868 MiB (24) |
| Playwright Test `v1.66.1` (`@playwright/test`) | 40/40 | 3.94 s | 1,671 MiB (16) | 4.26 s | 2,665 MiB (24) |
| `Thimorrow/bloodwright` `ec84778` (std & `--reuse-browser`) | 0/40 FAIL&ddagger; | — | — | — | — |

&ddagger; *Thimorrow's runner fails 0/40 in `probe.verifyChecked` (`Error: Element is not attached to the DOM`) when checkbox `onchange` re-renders the list.*

### Suite 3: Full-Chrome 161 CLI &amp; Multi-Session Parallel Daemon (Same Chrome 161, Cold vs Opt-In `--keep-warm`)

| Task (Chrome 161) | Playwright `v1.66.1` | **`v0.10.0` Cold (0 idle)** | **`v0.10.0 --keep-warm`** | Speedup (Cold / Keep-Warm) |
| :--- | ---: | ---: | ---: | ---: |
| Cold start (Win 11) | 967 ms | **368.1 ms** | **77.3 ms** | **2.63&times; / 12.5&times;** |
| Cold start (Linux) | 1,122 ms | **320.5 ms** | — | **3.50&times;** (592 MiB RSS / 228 PSS) |
| Read `example.com` (Win 11) | 1,058 ms | **421.8 ms** | **135.2 ms** | **2.51&times; / 7.8&times;** |
| Fill &amp; submit form (Win 11) | 1,270 ms | **447.7 ms** | **116.3 ms** | **2.84&times; / 10.9&times;** |
| Extract 200-row table (Win 11) | 881 ms | **378.2 ms** | **98.0 ms** | **2.33&times; / 9.0&times;** |
| Multi-step click flow (Win 11) | 1,570 ms | **675.5 ms** | **384.7 ms** | **2.32&times; / 4.1&times;** |
| Multi-step click flow (Linux) | 1,567 ms | **992.1 ms** | **769.6 ms** | **1.58&times; / 2.04&times;** |
| Full-page screenshot (Win 11) | 1,314 ms | **593.8 ms** | **266.5 ms** | **2.21&times; / 4.9&times;** |
| Full-page screenshot (Linux) | 1,133 ms | **650.9 ms** | **451.5 ms** | **1.74&times; / 2.51&times;** |
| Wait delayed 500 ms (Win 11) | 1,712 ms | **889.4 ms** | **594.9 ms** | **1.92&times; / 2.9&times;** |
| **5 parallel reads (1 daemon, Win 11)** | 1,275 ms | **615.6 ms** | — | **2.07&times; vs PW / 3.87&times; vs v0.8** |
| **5 parallel reads (1 daemon, Linux)** | 1,486 ms | **786.1 ms** | — | **1.89&times; vs PW &middot; &minus;38.3% RSS** (1,257 vs 2,035 MiB; 363 PSS) |

### Suite 4: Official Microsoft Playwright TodoMVC Suite (`microsoft/playwright/examples/todomvc`, 24 TS Specs, `--workers 4`, Win 11, same Chrome 158)

| Runner & Tested Version | Passed | Median Wall Time | vs Official Playwright |
| :--- | :---: | ---: | ---: |
| **`reyjakai/bloodwright v0.10.0 --share-browser --threads`** | **24/24** | **1.34 s** | **2.80&times; faster (#1)** |
| **`reyjakai/bloodwright v0.10.0 --share-browser`** | **24/24** | **1.39 s** | **2.71&times; faster** |
| Microsoft Playwright Test `v1.66.1` | 24/24 | 3.76 s | 1.00&times; |

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | 116.36 MiB | 121.05 MiB | 1.0&times; |
| `raihankhan-rk/bloodwright` (`node`) | 50.18 MiB | 50.88 MiB | 2.4&times; |
| `Thimorrow/bloodwright` (`form-test`, spawns Chrome eagerly) | 5.07 MiB | 7.04 MiB | 17.2&times; |
| **`reyjakai/bloodwright v0.10.0` (`bloodwright`, Blood + C)** | **2.70 MiB** | **3.27 MiB** | **37.0&times; less RAM** |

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

Or use `--keep-warm` (zero eager Chrome at startup; keeps the exact launched Chrome host warm for 30 s — configurable via `BLOODWRIGHT_KEEP_ALIVE_MS` — and automatically reaps when idle):

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "bloodwright",
      "args": ["mcp", "--keep-warm"]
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
bloodwright daemon start --keep-warm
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
bloodwright test --workers 4 --share-browser --threads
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

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all **27 MCP tools**, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_PROFILE`, `BLOODWRIGHT_CONFIG`, `BLOODWRIGHT_KEEP_ALIVE_MS`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**80/80** Linux core tests + **5/5** `optional-playwright`, **77/77** Windows `chrome-headless-shell` tests, **11/11** palantir tests, **24/24** Official Microsoft Playwright TodoMVC TypeScript specs, **19/19** strict Playwright parity evals, **6/6** GitHub Actions CI jobs, and unanimous **PASS (0 Critical, 0 Major, 0 Minor)** from two independent systems-safety &amp; parity auditors):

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

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, SWAR 64-bit JSON/Base64, fast Job-Object close, opt-in `--keep-warm` pool, zero-rAF motion tracker, isolated-world ARIA snapshotter, cross-origin OOPIF engine, native route/dialog/upload & Set-of-Mark screenshots, persistent profiles, syscall batching, and `--threads` E2E runner. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
