<p align="center">
  <img src="docs/assets/banner.png" alt="Bloodwright v0.3.0 — Native Blood + C Browser Automation & MCP Server" width="100%">
</p>

<p align="center">
  <a href="https://github.com/reyjakai/bloodwright/releases/tag/v0.3.0"><img alt="Release: v0.3.0" src="https://img.shields.io/github/v/release/reyjakai/bloodwright?color=ef4444&label=release&style=flat-square"></a>
  <a href="https://github.com/reyjakai/bloodwright/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/reyjakai/bloodwright/ci.yml?branch=main&style=flat-square&label=CI"></a>
  <a href="https://github.com/reyjakai/bloodwright/releases/latest"><img alt="Downloads" src="https://img.shields.io/github/downloads/reyjakai/bloodwright/total?style=flat-square&color=38bdf8"></a>
  <img alt="Native binary: ~1 MB Blood + C" src="https://img.shields.io/badge/binary-~1%20MB%20Blood%20%2B%20C-dc2626?style=flat-square">
  <img alt="Driver RAM: 2.96 MB" src="https://img.shields.io/badge/driver%20RAM-2.96%20MB%20RSS-16a34a?style=flat-square">
  <img alt="MCP 2025-11-25" src="https://img.shields.io/badge/MCP-2025--11--25-7c3aed?style=flat-square">
  <a href="LICENSE"><img alt="Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-3b82f6?style=flat-square"></a>
</p>

<p align="center">
  <strong>10.5×–15.5× faster than <code>@playwright/mcp</code>. Faster than direct <code>playwright-api</code>. ~1 MB native binary.</strong><br>
  A native <a href="https://github.com/blood-lang/blood">Blood</a> + C browser automation engine, CLI daemon, and MCP server with full Playwright parity over CDP.
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="#mcp-setup">MCP Setup</a> ·
  <a href="#playwright-parity">Playwright Parity</a> ·
  <a href="#build-from-source">Build from Source</a> ·
  <a href="#js--python-sdks">JS &amp; Python SDKs</a> ·
  <a href="docs/ARCHITECTURE.md">Architecture</a>
</p>

---

## Why Bloodwright?

Standard MCP browser servers (`@playwright/mcp`, Node.js wrappers) pay a massive Node.js + Playwright driver + 3 MB `Accessibility.getFullAXTree` tax on every single agent step.

**Bloodwright `v0.3.0`** replaces the entire driver, daemon, CDP transport, and MCP server with a single **~1 MB standalone native Blood + C executable**:

- **Zero Node.js runtime** for CLI, daemon, and MCP — starts in **~3 ms** and uses **2.96 MB RSS** (41× less driver RAM than `@playwright/mcp`'s `121 MB`).
- **Isolated-world in-page ARIA engine (`__bw_rt`)** — runs inside a dedicated Chromium CDP isolated world (invisible to page scripts, immune to prototype pollution) using Blink `checkVisibility()` instead of multi-megabyte AXTree dumps. 500-row table snapshots drop from **201 ms → 15–40 ms**; diff snapshots take **0.5–0.8 ms**.
- **Fused cold-start & syscall-batched CDP** — batches `Page.enable`, lifecycle events, isolated-world registration, and `Page.navigate` into **1 RTT / 1 syscall**, and coalesces clicks and pipelined typing (up to 256 events) with 64-bit XOR WebSocket masking (Windows) or raw `--remote-debugging-pipe` (Linux).
- **Zero-polling Windows IPC** — uses OVERLAPPED Named Pipes (`PIPE_REJECT_REMOTE_CLIENTS`), manual-reset Named Events, Job Object IOCP process-tree cleanup, and `NetworkServiceInProcess2` on both Linux and Windows.
- **Full Playwright parity** — 20 MCP tools, MCP `2025-11-25`, 4-worker session pool, exact 2-rAF animation stability, Shadow DOM (`<slot>`, `>` child combinators), nested same-origin `<iframe>`s, and strict security containment.

---

## Install

### Prebuilt Native Binaries (Recommended — Zero Dependencies)

Download from **[GitHub Releases (`v0.3.0`)](https://github.com/reyjakai/bloodwright/releases/tag/v0.3.0)**:

| Platform | Binary | Size | Download |
| :--- | :--- | ---: | :--- |
| **Windows x64** | `bloodwright.exe` | 1.00 MiB | [Download `bloodwright.exe`](https://github.com/reyjakai/bloodwright/releases/download/v0.3.0/bloodwright.exe) |
| **Linux x64** | `bloodwright-linux-x86_64` | 1.00 MiB | [Download `bloodwright-linux-x86_64`](https://github.com/reyjakai/bloodwright/releases/download/v0.3.0/bloodwright-linux-x86_64) |
| **Checksums** | `SHA256SUMS.txt` | — | [View `SHA256SUMS.txt`](https://github.com/reyjakai/bloodwright/releases/download/v0.3.0/SHA256SUMS.txt) |

**Linux x64 quick install:**

```sh
mkdir -p ~/.local/bin
curl -fsSL https://github.com/reyjakai/bloodwright/releases/download/v0.3.0/bloodwright-linux-x86_64 -o ~/.local/bin/bloodwright
chmod +x ~/.local/bin/bloodwright
bloodwright --version
```

**Windows x64 quick install (PowerShell):**

```powershell
New-Item -ItemType Directory -Force "$env:USERPROFILE\.local\bin" | Out-Null
Invoke-WebRequest https://github.com/reyjakai/bloodwright/releases/download/v0.3.0/bloodwright.exe -OutFile "$env:USERPROFILE\.local\bin\bloodwright.exe"
& "$env:USERPROFILE\.local\bin\bloodwright.exe" --version
```

**Agent Skill:**

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

---

## Benchmarks

<p align="center">
  <img src="docs/assets/benchmarks-v0.3.0.png" alt="Bloodwright v0.3.0 Real-World Benchmarks — Linux x86_64 and Windows 11" width="100%">
</p>

All arms execute the **exact same `chrome-headless-shell` binary**, strict `waitUntil: 'load'`, verified server POSTs, and 3 alternating runs per task via [`benchmarks/real-tasks-bench.mjs`](benchmarks/real-tasks-bench.mjs). Raw JSON files: [`results-linux-v0.3.0.json`](benchmarks/results-linux-v0.3.0.json), [`results-linux-shadow-v0.3.0.json`](benchmarks/results-linux-shadow-v0.3.0.json), [`results-windows-v0.3.0.json`](benchmarks/results-windows-v0.3.0.json), [`results-windows-shadow-v0.3.0.json`](benchmarks/results-windows-shadow-v0.3.0.json).

### Linux x86_64 (`chrome-headless-shell 158.0.8127.88`, median ms)

| Task | `@playwright/mcp` | `playwright-api` (direct) | `upstream-cli` | `upstream-mcp` | **`v0.3.0 native-cli`** | **`v0.3.0 native-mcp`** | vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,880.3 ms | 318.9 ms | 915.8 ms | 274.0 ms | 263.1 ms | **236.4 ms** | **12.2×** |
| E-commerce Cart | 4,107.0 ms | 345.4 ms | 1,205.9 ms | 309.6 ms | 306.2 ms | **274.3 ms** | **15.0×** |
| Settings Wizard | 3,940.9 ms | 345.1 ms | 1,062.5 ms | 306.4 ms | **307.3 ms** | 344.1 ms | **11.5×** |
| 200-Row SPA + 50-Char Type + Eval | 4,417.3 ms | 462.4 ms | 1,270.5 ms | 608.2 ms | **332.5 ms** | 364.2 ms | **12.1×** |
| 500-Row Table + 100-Char Type + Eval | 5,095.3 ms | 756.1 ms | 1,689.9 ms | 1,077.0 ms | 464.2 ms | **448.8 ms** | **11.4×** |
| Warm 24-Step Multi-Page Workflow | 12,814.2 ms | 1,141.1 ms | 3,539.6 ms | 868.9 ms | 908.8 ms | **824.4 ms** | **15.5×** |
| Shadow DOM + Iframe + Sticky + Date/Color | 3,428.2 ms | 338.8 ms | — | — | 236.9 ms | **226.3 ms** | **15.1×** |
| Slow-Asset Site (2.2 s tracker) | 4,454.4 ms | 2,392.6 ms | 2,743.2 ms | 2,429.3 ms | **2,388.6 ms** | 2,393.5 ms | **1.9×** |

### Windows 11 x64 (`chrome-headless-shell 159.0.8154.112`, median ms)

| Task | `@playwright/mcp` | `playwright-api` (direct) | `upstream-cli` | `upstream-mcp` | **`v0.3.0 native-cli`** | **`v0.3.0 native-mcp`** | vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Dashboard CRUD | 2,746.1 ms | 267.0 ms | 1,951.5 ms | 328.9 ms | 414.8 ms | **262.1 ms** | **10.5×** |
| E-commerce Cart | 3,795.4 ms | 319.4 ms | 2,680.8 ms | 342.5 ms | 620.6 ms | **337.2 ms** | **11.3×** |
| Settings Wizard | 3,823.0 ms | 322.4 ms | 2,248.8 ms | 375.5 ms | 505.3 ms | **320.4 ms** | **11.9×** |
| 200-Row SPA + 50-Char Type + Eval | 4,025.4 ms | 373.3 ms | 2,366.8 ms | 509.7 ms | 501.4 ms | **297.5 ms** | **13.5×** |
| 500-Row Table + 100-Char Type + Eval | 4,460.2 ms | 518.5 ms | 2,641.5 ms | 864.6 ms | 553.3 ms | **379.1 ms** | **11.8×** |
| Warm 24-Step Multi-Page Workflow | 12,226.2 ms | 901.8 ms | 4,974.9 ms | 786.6 ms | 1,495.3 ms | **787.9 ms** | **15.5×** |
| Shadow DOM + Iframe + Sticky + Date/Color | 3,293.3 ms | 313.2 ms | — | — | 413.8 ms | **270.4 ms** | **12.2×** |
| Slow-Asset Site (2.2 s tracker) | 4,354.6 ms | 2,408.4 ms | 3,703.2 ms | 2,495.8 ms | 2,506.5 ms | **2,441.5 ms** | **1.8×** |

### MCP Driver Memory (Linux `VmRSS`, excluding Chrome)

| Driver | Idle RSS | Active RSS (`about:blank`) | Reduction vs `@playwright/mcp` |
| :--- | ---: | ---: | ---: |
| `@playwright/mcp` (Node.js) | 115.68 MB | 121.04 MB | 1.0× |
| Upstream `bloodwright mcp` (Node.js) | 50.02 MB | 50.71 MB | 2.4× |
| **Native `bloodwright mcp` (Blood + C)** | **2.62 MB** | **2.96 MB** | **40.9× less RAM** |

---

## MCP Setup

Works out of the box with **GitHub Copilot**, **T3 Code**, **Claude Code**, **Cursor**, and any MCP `2024-11-05` / `2025-03-26` / `2025-11-25` client:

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

### CLI Quickstart

```sh
bloodwright open https://example.com --engine chromium
bloodwright snapshot --interactive
bloodwright click @e2
bloodwright snapshot --diff
bloodwright close
```

See [docs/AGENTS.md](docs/AGENTS.md) and [skills/bloodwright/SKILL.md](skills/bloodwright/SKILL.md) for all 20 tools, session isolation (`--session`), environment variables (`BLOODWRIGHT_BROWSER_PATH`, `BLOODWRIGHT_MCP_OUTPUT_DIR`), and security controls.

---

## Playwright Parity

Every optimization is verified against real `playwright-core` on the same Chromium build (**27/27** integration & parity tests + **19/19** strict Playwright parity evals + independent differential & systems-safety audits):

- **Selectors**: CSS, `role=` / `internal:role=` (name, regex, `disabled`, `checked`, `pressed`, `expanded`, `selected`, `level`, `include-hidden`, explicit-role override checks), `text=`, `:has-text()`, `:visible`, `data-testid=`, `xpath=`, `nth=`, `>>` chaining, `internal:control=enter-frame`, Shadow DOM descendant & `>` child combinators.
- **Actionability**: Auto-wait (`attached` / `visible` / `enabled`), exact 2-rAF animation stability (`0%` premature clicks across CSS `@keyframes`, `transition`, `rAF`, and `setInterval`), deep shadow-piercing hit tests, sticky-header & parent-over-iframe obscuration checks.
- **ARIA Snapshots**: Isolated-world traversal with composed `<slot>` projection & fallback, `display: contents`, `<details>`/`<summary>`, `<optgroup>`, `<fieldset disabled>` + `<legend>` exception, `content-visibility: hidden`, Shadow DOM `accName` scoping (`el.labels`), presentational role conflict resolution, password bullet masking, and line-level `--diff`.
- **Input & Dialogs**: Trusted `Input.dispatchMouseEvent` / `Input.dispatchKeyEvent` / `Input.insertText` (chords like `Control++`, `Numpad0`, `\t`, `\n`, emoji), `date`/`time`/`color`/`range`/`number`/`contenteditable`, automatic `beforeunload` accept & `alert`/`confirm`/`prompt` dismiss.
- **Security & Hygiene**: Isolated world undetectable from main world, URL allowlist (`http`/`https`/`about:blank`), screenshot directory containment with symlink checks, 1 MiB line cap, 32-item batch cap, 16 in-flight cap, stripped secret-like env vars, strict private ACLs / `0700` Unix sockets, and 0 orphaned browsers or leaked profiles under concurrent stress.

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

Originally forked from [`raihankhan-rk/bloodwright`](https://github.com/raihankhan-rk/bloodwright) and extended with the native Blood + C CDP engine, isolated-world ARIA snapshotter, syscall batching, and Windows OVERLAPPED IPC. Licensed under [Apache 2.0](LICENSE). See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md).
