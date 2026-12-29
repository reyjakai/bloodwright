<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.5.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.5.0"><img alt="Release: v0.5.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: 1.2 MB Blood + C" src="https://img.shields.io/badge/binary-1.2%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.70 MB idle / 3.27 MB active" src="https://img.shields.io/badge/driver%20RAM-3.27%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>#1 across Windows, Linux &amp; Official Playwright TodoMVC. Up to 30.4&times; faster than <code>@playwright/mcp</code>. Up to 24.1&times; faster than <code>Thimorrow/bloodwright</code> named MCP. Up to 3.0&times; faster than <code>raihankhan-rk/bloodwright v0.4.0</code>. 1.2 MB native binary.</strong><br>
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

Standard MCP browser servers (`@playwright/mcp`, Node.js wrappers) pay a massive Node.js + Playwright driver + multi-megabyte `Accessibility.getFullAXTree` tax on every single agent step.

**Bloodwright `v0.5.0`** replaces the entire driver, daemon, CDP transport, and MCP server with a single **1.2 MB standalone native Blood + C executable**:

- **Zero Node.js runtime** for CLI, daemon, and MCP — starts in **~3 ms** and uses **2.70 MiB idle / 3.27 MiB active RSS** (**37&times; less driver RAM** than `@playwright/mcp`'s `121 MiB`, and **2.2&times; less** than `Thimorrow/bloodwright`'s `7.04 MiB`).
- **Smart 1-rAF actionability, fused snapshots & zero-alloc CDP** (`v0.5.0`) — skips redundant `scrollIntoView` and double-rAF waits on static, unclipped, non-animating targets (preserving full 2-rAF settle whenever scrolled, overflow-clipped, or any animation/transition across document/shadow-root/slot/parent-iframe is running or pending, plus an 8 ms vsync-edge guard), optional fused `snapshot: "full" | "diff"` directly on action tools, and zero-alloc reusable TX/RX CDP buffers with O(N) compaction.
- **Full cross-origin iframe & OOPIF support** — `frames` / `browser_frames` tool (**24 MCP tools**), unified `snapshot` across visible site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes with unified `@eN` refs, `--frame` / `frame` targeting (by index, ID, HTML `name`, URL substring, or CSS selector), and scrolled document-coordinate hit testing with transient host-overlay auto-wait.
- **Persistent sign-in profiles** — `--profile <name|dir>` on `open` and `mcp`, `BLOODWRIGHT_PROFILE`, and `config.json` for reusing Microsoft 365 / SSO sessions across runs (strictly blocked as an untrusted argument in MCP `browser_open`/`browser_batch`, with symlink/reparse hardening and concurrent multi-session `SingletonLock` guards).
- **Actionable diagnostics, `--force` & `(x, y)` coordinates** — distinct missing/hidden/disabled/detached timeout errors, exact intercepting element descriptions (`intercepted by <tag#id.cls> at (x, y)`), opt-in `--force` / `force: true`, and coordinate `click`/`hover` (`--x`, `--y`).
- **Zero-friction Windows & PowerShell UX** — `config.json` (`%APPDATA%\bloodwright\config.json` / `~/.config/bloodwright/config.json`), Windows `HKCU\Environment` fallback for `BLOODWRIGHT_BROWSER_PATH`, PowerShell-proof `eval -` (stdin) and `eval --file <path>` (UTF-8 BOM safe), hardened Windows Job Object + Toolhelp32 process-tree cleanup, and cwd-first `playwright-peer.js` resolution.
- **Slab arena JSON, `--warm` standby pool, `browser_batch` & ring buffers** — 16 KiB bump-pointer slab arena, isolated-world in-page ARIA engine (`__bw_rt`), pre-warmed headless Chrome pool (`--warm`), up to 64 validated actions in one `browser_batch` / `bloodwright run`, and zero-overhead `browser_console` + `browser_network` ring buffers.
- **Pipelined shared-Chrome parallel E2E runner (`bloodwright test --workers 4 --share-browser`)** (`v0.5.0`) — eager parallel Chrome launch, option-independent raw `BrowserContext` pre-warming, bounded background disposal, and chunked pipelined `type()`: **#1 on Official Microsoft Playwright TodoMVC (`2.24 s`)** and **#1 on Linux 40-test E2E (`3.14 s` / `3.24 s` @ `1,109 MiB` — 2.29&times; less RAM than Playwright Test)**.

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.5.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.5.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.20 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.5.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.19 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.5.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.5.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.5.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.5.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/bloodwright-v0.5.0-benchmarks.png" alt="Bloodwright v0.5.0 Head-to-Head Benchmarks vs Playwright v1.66.1, Thimorrow/bloodwright ec84778, and raihankhan-rk/bloodwright v0.4.0" width="100%">
</p>

All arms execute the **exact same `chrome-headless-shell` binary**, verified DOM state, and 3 alternating runs per task via [`benchmarks/compare-all-bench.mjs`](benchmarks/compare-all-bench.mjs).

**Exact tested versions (Dec 29, 2026):**
- **`reyjakai/bloodwright`**: `v0.5.0` (`51a9797`, Blood `0.0.26` + C native binary, `1.2 MB`)
- **`raihankhan-rk/bloodwright`**: `v0.4.0` (`07fca3a`, latest Node.js CDP with PR #64 `browser_batch` & PR #62 runner optimizations)
- **`Thimorrow/bloodwright`**: `main` (`ec84778`, bleeding-edge rebuilt on Blood `0.0.26` with PR #88 faster clicks & PR #89)
- **`Playwright`**: `v1.66.1` (`@playwright/mcp`, `playwright-core`, `@playwright/test`)

### Suite 1: AI Agent / MCP Head-to-Head (Windows 11 x64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.5.0` cold** | **`v0.5.0 --warm`** | **`v0.5.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,339.4 ms | 1,651.0 ms | 99.3 ms* | 217.1 ms | 262.2 ms | 240.9 ms | 181.1 ms | **79.8 ms** | 81.6 ms |
| E-commerce Cart | 3,426.7 ms | 2,718.7 ms | 143.8 ms* | 249.0 ms | 305.1 ms | 283.6 ms | 222.3 ms | **112.7 ms** | 116.5 ms |
| 500-Row Enterprise Table + 60-Char Type | 2,637.3 ms | 1,410.7 ms | FAILED | 433.0 ms | 458.8 ms | 363.0 ms | 232.1 ms | **143.4 ms** | 146.6 ms |
| 24-Step Multi-Page Agent Loop | 6,877.9 ms | 5,088.3 ms | FAILED | 364.6 ms | 410.4 ms | 501.2 ms | 350.5 ms | **244.1 ms** | 246.7 ms |

### Suite 1: AI Agent / MCP Head-to-Head (Linux x86_64, median ms)

| Task | `@playwright/mcp` `v1.66.1` | `Thimorrow` `ec84778` named | `Thimorrow` `ec84778` step* | `raihankhan-rk` `v0.4.0` MCP | `raihankhan-rk` `v0.4.0` batch | `playwright-api` `v1.66.1` | **`v0.5.0` cold** | **`v0.5.0 --warm`** | **`v0.5.0 batch`** |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,440.0 ms | 1,700.7 ms | 115.6 ms* | 224.6 ms | 248.2 ms | 320.9 ms | 200.0 ms | 115.5 ms | **114.7 ms** |
| E-commerce Cart | 3,525.2 ms | 2,763.8 ms | 171.5 ms* | 238.2 ms | 288.2 ms | 317.8 ms | 223.8 ms | 146.5 ms | **131.9 ms** |
| 500-Row Enterprise Table + 60-Char Type | 3,063.7 ms | 1,740.7 ms | FAILED | 598.4 ms | 593.4 ms | 550.8 ms | 289.6 ms | **230.7 ms** | 248.6 ms |
| 24-Step Multi-Page Agent Loop | 7,272.7 ms | 5,407.8 ms | FAILED | 396.9 ms | 455.3 ms | 635.7 ms | 389.4 ms | **332.1 ms** | 335.8 ms |

\* *`Thimorrow` `browser_step` skips initial ARIA snapshots on navigation (only observing once at the end) and fails (`action failed`) on both the 500-row Enterprise and 24-step Multi-Page tasks. `reyjakai v0.5.0` beats even `Thimorrow` `browser_step` on every task across both Windows and Linux while performing full ARIA snapshots and Playwright actionability checks.*

### Suite 2: 40-Test Sharded E2E Runner (`--workers 4`, identical `@playwright/test` specs)

| Runner & Tested Version | Passed | Win 11 Time | Win 11 Peak RAM (Chromes) | Linux Time | Linux Peak RAM (Chromes) |
| :--- | :---: | ---: | ---: | ---: | ---: |
| **`reyjakai/bloodwright v0.5.0 --share-browser`** | **40/40** | 3.08 s | **783 MiB (7)** | 3.24 s | **1,109 MiB (9)** |
| **`reyjakai/bloodwright v0.5.0`** (isolated) | **40/40** | 2.89 s | 1,199 MiB (16) | **3.14 s** | 1,837 MiB (24) |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 40/40 | **2.85 s** | 1,196 MiB (16) | 3.31 s | 1,841 MiB (24) |
| Playwright Test `v1.66.1` (`@playwright/test`) | 40/40 | 4.11 s | 1,576 MiB (16) | 5.96 s | 2,536 MiB (24) |
| `Thimorrow/bloodwright` `ec84778` (std & `--reuse-browser`) | 0/40 FAIL&ddagger; | — | — | — | — |

&ddagger; *Thimorrow's runner fails 0/40 in `probe.verifyChecked` (`Error: Element is not attached to the DOM`) when checkbox `onchange` re-renders the list.*

### Suite 3: Official Microsoft Playwright TodoMVC Suite (`microsoft/playwright/examples/todomvc`, 24 TS Specs, `--workers 4`, Win 11)

| Runner & Tested Version | Passed | Median Wall Time | vs Official Playwright |
| :--- | :---: | ---: | ---: |
| **`reyjakai/bloodwright v0.5.0 --share-browser`** | **24/24** | **2.24 s** | **1.63&times; faster (#1)** |
| `raihankhan-rk/bloodwright v0.4.0` (`07fca3a`) | 24/24 | 2.36 s | 1.55&times; faster |
| **`reyjakai/bloodwright v0.5.0`** (isolated) | **24/24** | **2.42 s** | **1.51&times; faster** |
| `Thimorrow/bloodwright` `ec84778` (fair config) | 24/24 | 3.02 s | 1.21&times; faster |
| Microsoft Playwright Test `v1.66.1` (video off) | 24/24 | 3.66 s | 1.00&times; |

### MCP Driver Memory (Linux `/proc` `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (`node`) | 116.36 MiB | 121.05 MiB | 1.0&times; |
| `raihankhan-rk/bloodwright` (`node`) | 50.18 MiB | 50.88 MiB | 2.4&times; |
| `Thimorrow/bloodwright` (`form-test`, spawns Chrome eagerly) | 5.07 MiB | 7.04 MiB | 17.2&times; |
| **`reyjakai/bloodwright v0.5.0` (`bloodwright`, Blood + C)** | **2.70 MiB** | **3.27 MiB** | **37.0&times; less RAM** |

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
bloodwright open https://example.com --profile work
bloodwright frames
bloodwright snapshot --interactive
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

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all 24 MCP tools, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_PROFILE`, `BLOODWRIGHT_CONFIG`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**76/76** Linux tests, **73/73** Windows `chrome-headless-shell` tests, **8/8** full site-isolated Microsoft Edge OOPIF tests, **6/6** GitHub Actions CI jobs including strict Playwright parity evals, and unanimous PASS from two independent systems-safety & security audits):

- **Cross-Origin Frames & OOPIFs**: Unified snapshot & `@eN` refs across site-isolated OOPIFs and in-process cross-origin/`data:`/sandboxed iframes, `frames`/`browser_frames`, `--frame` targeting by index/ID/name/URL/selector, and scrolled document-coordinate hit verification with host-overlay auto-wait.
- **Selectors**: CSS, `role=` / `internal:role=` (name, regex, `disabled`, `checked`, `pressed`, `expanded`, `selected`, `level`, `include-hidden`, explicit-role override checks), `text=`, `:has-text()`, `:visible`, `data-testid=`, `xpath=`, `nth=`, `>>` chaining, `internal:control=enter-frame`, Shadow DOM descendant & `>` child combinators.
- **Actionability**: Auto-wait (`attached` / `visible` / `enabled`), smart 1-rAF stability with full 2-rAF fallback on scroll, overflow-clipping, or any running/pending animation across document/shadow-root/slot/parent-iframe (`0%` premature clicks across CSS `@keyframes`, `transition`, `rAF`, ancestor & sibling transitions) + 8 ms vsync-edge guard & throttled-OOPIF fallback, deep shadow-piercing hit tests, named overlay blocker reporting, `--force` / `(x, y)` pointer actions, and sticky-header & parent-over-iframe obscuration checks.
- **ARIA Snapshots**: Isolated-world traversal with composed `<slot>` projection & fallback, `display: contents`, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>` exception, `content-visibility: hidden`, Shadow DOM `accName` scoping (`el.labels`), presentational role conflict resolution, password bullet masking, and line-level `--diff`.
- **Input & Dialogs**: Trusted `Input.dispatchMouseEvent` / `Input.dispatchKeyEvent` / `Input.insertText` (chords like `Control++`, `Numpad0`, `\t`, `\n`, emoji), `date`/`time`/`color`/`range`/`number`/`contenteditable`, automatic `beforeunload` accept & `alert`/`confirm`/`prompt` dismiss (including OOPIF dialogs).
- **Security & Hygiene**: Isolated world undetectable from main world, URL allowlist (`http`/`https`/`about:blank`), screenshot directory containment with symlink checks, untrusted MCP `profile` arg rejection, persistent-profile symlink/reparse & `SingletonLock` guards, 1 MiB line cap, 32-item batch cap, 16 in-flight cap, stripped secret-like env vars, strict private ACLs / `0700` Unix sockets, and 0 orphaned browsers or leaked profiles under concurrent stress.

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

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, isolated-world ARIA snapshotter, cross-origin OOPIF engine, persistent profiles, syscall batching, and Windows OVERLAPPED IPC. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
