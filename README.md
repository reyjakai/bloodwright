<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.7.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.7.0"><img alt="Release: v0.7.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: 1.3 MB Blood + C" src="https://img.shields.io/badge/binary-1.3%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.70 MB idle / 3.27 MB active" src="https://img.shields.io/badge/driver%20RAM-3.27%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>#1 across Windows, Linux &amp; Official Playwright TodoMVC. Up to 107.5&times; faster than <code>@playwright/mcp</code>. Up to 9.0&times; faster than raw <code>playwright-core</code> API. Up to 9.6&times; faster than <code>raihankhan-rk/bloodwright v0.4.0</code> batch. 1.3 MB native binary.</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, CLI daemon, and MCP server with full Playwright parity over CDP.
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

**Bloodwright `v0.7.0`** replaces the entire driver, daemon, CDP transport, and MCP server with a single **1.3 MB standalone native Blood + C executable**:

- **Zero Node.js runtime** for CLI, daemon, and MCP — starts in **~3 ms** and uses **2.70 MiB idle / 3.27 MiB active RSS** (**37&times; less driver RAM** than `@playwright/mcp`'s `121 MiB`, and **2.2&times; less** than `Thimorrow/bloodwright`'s `7.04 MiB`).
- **Standby `FontCache` / `LayoutNG` Warm-Up & Zero-Contention Warm Pool** (`v0.7.0`) — pre-warms DirectWrite/FreeType font shaping and form/table layout on untouched standby `about:blank` without locking origin or leaving DOM residue, while a 350 ms refill debounce prevents replacement Chrome spawn from contending with active navigation bursts (**`29.4 ms`** Dashboard CRUD, **`31.6 ms`** E-commerce Cart — **107.5&times; faster than `@playwright/mcp`**).
- **O(N) ARIA Snap, O(1) Root Cache & Zero-rAF Verified Static Clicks** (`v0.6.0`–`v0.7.0`) — per-root `<label for>` WeakMap replaces O(N²) `el.labels` scans (**`19.4 ms -> 0.4 ms`**, 48&times; faster on 500-row tables), fail-safe `attachShadow` / `setHTMLUnsafe` / `MutationObserver` root caching eliminates redundant DOM walks, synchronous zero-Promise `clickPrep` bypasses 60 Hz vsync on static targets (**`~19 ms -> 0.9–2.1 ms`**), and internal `<input>`/`<textarea>` scroll filtering eliminates spurious 32 ms waits after long typing (**500-Row Enterprise SPA cut from `132.2 ms` to `71.9 ms`**).
- **Zero-Copy `browser_batch` Dispatch & Fused Snapshots** — dispatches batch steps with borrowed stack `BwJsonKV` views (no intermediate JSON serialize/re-parse), optional fused `snapshot: "full" | "diff"` directly on action tools, `--disable-renderer-accessibility` in headless native C, and zero-alloc reusable TX/RX CDP buffers.
- **Native Network Interception (`browser_route` & `blockAssets`)** — pure abort rules use zero-overhead `Network.setBlockedURLs`; fulfill mocks and `resourceType` filters automatically upgrade to LIFO `Fetch.enable` across all tabs and attached OOPIFs with transactional rollback.
- **Native JS Dialogs (`browser_dialog`), File Uploads (`browser_upload`) & Set-of-Mark Screenshots (`annotate: true`)** — **27 MCP tools** total: per-tab 64-entry dialog ring + configurable accept/dismiss/prompt policy, Shadow DOM & OOPIF `<input type="file">` uploads with strict path containment, and numbered ref badge overlays on viewport or `fullPage` screenshots.
- **Full cross-origin iframe & OOPIF support** — `frames` / `browser_frames`, unified `snapshot` across visible site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes with unified `@eN` refs, `--frame` / `frame` targeting (by index, ID, HTML `name`, URL substring, or CSS selector), and scrolled document-coordinate hit testing with transient host-overlay auto-wait.
- **Persistent sign-in profiles & zero-friction Windows/PowerShell UX** — `--profile <name|dir>`, `config.json`, Windows `HKCU\Environment` fallback for `BLOODWRIGHT_BROWSER_PATH`, PowerShell-proof `eval -` (stdin) and `eval --file <path>`, hardened Job Object + Toolhelp32 cleanup, and actionable diagnostics (`--force`, `(x, y)` click/hover, exact intercepting element descriptions).
- **Ultra-Fast Parallel E2E Test Runner (`bloodwright test --workers 4 --share-browser`)** (`v0.7.0`) — pre-warmed attached `Page` overlapping test N+1 creation with test N, pipelined `Mouse.click`, zero-rAF verified static clicks, `page.route()`/`unroute()`, `page.on('dialog', ...)`, `locator.setInputFiles()`, 1-RTT `Page.setContent()`, and eager parallel Chrome launch: **#1 on Windows (`2.08 s` / `1,048 MiB`, 2.04&times; faster than Playwright Test), Linux (`2.75 s`, 2.10&times; faster than Playwright Test), and Official Microsoft Playwright TodoMVC (`2.64 s` / `1,155 MiB`)**.

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.7.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.7.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.32 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.7.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.30 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.7.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.7.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.7.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.7.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/bloodwright-v0.7.0-benchmarks.png" alt="Bloodwright v0.7.0 Head-to-Head Benchmarks vs Playwright v1.66.1, Thimorrow/bloodwright ec84778, and raihankhan-rk/bloodwright v0.4.0" width="100%">
</p>

All arms execute the **exact same `chrome-headless-shell` binary**, verified DOM state, and 3 alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

**Exact tested versions (Dec 30, 2026):**
- **`reyjakai/bloodwright`**: `v0.7.0` (`ba3fe92`, Blood `0.0.26` + C native binary, `1.3 MB`)
- **`raihankhan-rk/bloodwright`**: `v0.4.0` (`07fca3a`, Node.js CDP with PR #64 `browser_batch` & PR #62 runner optimizations)
- **`Thimorrow/bloodwright`**: `main` (`ec84778`, bleeding-edge rebuilt on Blood `0.0.26` with PR #88 faster clicks & PR #89)
- **`Playwright`**: `v1.66.1` (`@playwright/mcp`, `playwright-core`, `@playwright/test`)

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.7.0` cold** | **`v0.7.0 --warm`** | **`v0.7.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,319.8 ms | 1,657.1 ms | 105.7 ms* | 216.7 ms | 262.6 ms | 255.7 ms | 130.8 ms | 30.6 ms | **29.4 ms** |
| E-commerce Cart | 3,396.4 ms | 2,722.5 ms | 147.5 ms* | 247.5 ms | 302.5 ms | 283.1 ms | 132.5 ms | 33.0 ms | **31.6 ms** |
| 500-Row Enterprise Table + 60-Char Type | 2,692.6 ms | 1,418.5 ms | FAILED | 427.0 ms | 457.8 ms | 363.1 ms | 172.9 ms | 73.5 ms | **71.9 ms** |
| 22-Step Multi-Page Agent Loop | 6,899.2 ms | 5,092.8 ms | FAILED | 347.0 ms | 398.8 ms | 498.4 ms | 194.4 ms | 87.3 ms | **84.0 ms** |

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.7.0` cold** | **`v0.7.0 --warm`** | **`v0.7.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,533.0 ms | 1,704.3 ms | 154.0 ms* | 245.3 ms | 310.1 ms | 297.1 ms | 175.0 ms | 68.7 ms | **50.5 ms** |
| E-commerce Cart | 3,505.2 ms | 2,772.0 ms | 165.9 ms* | 249.9 ms | 296.4 ms | 340.7 ms | 158.9 ms | 49.4 ms | **48.1 ms** |
| 500-Row Enterprise Table + 60-Char Type | 3,051.9 ms | 1,792.0 ms | FAILED | 755.3 ms | 709.0 ms | 620.1 ms | 340.3 ms | 205.9 ms | **168.7 ms** |
| 22-Step Multi-Page Agent Loop | 7,261.6 ms | 5,443.6 ms | FAILED | 414.4 ms | 449.0 ms | 625.6 ms | 296.7 ms | 161.6 ms | **156.6 ms** |

\* *`Thimorrow` `browser_step` skips initial ARIA snapshots on navigation (only observing once at the end) and fails (`action failed`) on both the 500-row Enterprise and 22-step Multi-Page tasks. `reyjakai v0.7.0` beats even `Thimorrow` `browser_step` by up to **4.7&times;** while performing full ARIA snapshots and Playwright actionability checks.*

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs)

| Runner & Tested Version | Passed | Win 11 Time | Win 11 Peak RAM (Chromes) | Linux Time | Linux Peak RAM (Chromes) |
| :--- | :---: | ---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.7.0 --share-browser`** | **40/40** | **2.08 s** | **1,048 MiB (11)** | 3.34 s | **1,458 MiB (13)** |
| **`reyjakai/bloodwright v0.7.0`** (isolated) | **40/40** | 2.21 s | 1,463 MiB (20) | **2.75 s** | 2,186 MiB (28) |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 40/40 | 3.07 s | 1,195 MiB (16) | 3.23 s | 1,865 MiB (24) |
| Playwright Test `v1.66.1` (`@playwright/test`) | 40/40 | 4.24 s | 1,549 MiB (16) | 5.77 s | 2,665 MiB (24) |
| `Thimorrow/bloodwright` `ec84778` (std & `--reuse-browser`) | 0/40 FAIL&ddagger; | — | — | — | — |

&ddagger; *Thimorrow's runner fails 0/40 in `probe.verifyChecked` (`Error: Element is not attached to the DOM`) when checkbox `onchange` re-renders the list.*

### Suite 3: Official Microsoft Playwright TodoMVC Suite (`microsoft/playwright/examples/todomvc`, 24 TS Specs, `--workers 4`, Win 11)

| Runner & Tested Version | Passed | Median Wall Time | Peak RAM (Chromes) | vs Official Playwright |
| :--- | :---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.7.0 --share-browser`** | **24/24** | **2.64 s** | **1,155 MiB (11)** | **1.28&times; faster (#1 &minus;25% RAM)** |
| **`reyjakai/bloodwright v0.7.0`** (isolated) | **24/24** | **2.67 s** | 1,536 MiB (20) | **1.27&times; faster** |
| Microsoft Playwright Test `v1.66.1` (video off) | 24/24 | 3.39 s | 1,543 MiB (16) | 1.00&times; |

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | 116.36 MiB | 121.05 MiB | 1.0&times; |
| `raihankhan-rk/bloodwright` (`node`) | 50.18 MiB | 50.88 MiB | 2.4&times; |
| `Thimorrow/bloodwright` (`form-test`, spawns Chrome eagerly) | 5.07 MiB | 7.04 MiB | 17.2&times; |
| **`reyjakai/bloodwright v0.7.0` (`bloodwright`, Blood + C)** | **2.70 MiB** | **3.27 MiB** | **37.0&times; less RAM** |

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

Every optimization is verified against real `playwright-core` on the same Chromium build (**73/73** Linux core tests + **5/5** `optional-playwright`, **70/70** Windows `chrome-headless-shell` tests, **9/9** full site-isolated Microsoft Edge OOPIF tests, **24/24** Official Microsoft Playwright TodoMVC TypeScript specs, **6/6** GitHub Actions CI jobs including strict Playwright parity evals, and unanimous **PASS (0 Critical, 0 Major, 0 Minor)** from two independent systems-safety & parity auditors):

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
