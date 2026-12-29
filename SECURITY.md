# Security policy

## Report a vulnerability privately

Use [GitHub Security Advisories](https://github.com/reyjakai/bloodwright/security/advisories/new) to report a Bloodwright vulnerability to the maintainers. Do not file a public issue or pull request. Include the affected revision or version, platform, impact, and safe reproduction steps. Do not include real credentials or personal data.

For an issue in Blood, Blood Browser, or Playwright itself, follow that upstream project's reporting policy.

## Current security posture

Security fixes target the latest release, currently `0.3.0` (native binaries on [GitHub Releases](https://github.com/reyjakai/bloodwright/releases), plus JS/TS and Python packages). Earlier releases are unsupported; upgrade to `0.3.0`.

Bloodwright launches and drives the browser you choose; it does not add a sandbox of its own. With Chrome or Chromium, keep Chromium's sandbox enabled. Treat browser debugging endpoints as privileged and keep them local or otherwise isolated.

Blood Browser is optional and not production-ready. It currently uses Blood's unaudited TLS implementation, and its worker processes provide crash containment, **not** a security sandbox. Use it only with trusted content and synthetic data; do not give it credentials or run it against untrusted websites or in production.

Replacing the TLS implementation with an audited dependency and adding OS-level worker sandboxing are [roadmap items](docs/ARCHITECTURE.md#roadmap), not available protections.

Treat browser executable paths, PATH, environment overrides, launch arguments, and CDP URLs as trusted configuration, not user input. Browser auto-discovery in the SDKs ignores relative PATH entries. Keep Chromium's sandbox enabled and do not expose debugging endpoints to untrusted networks.

## MCP server

Run the stdio MCP server only for trusted local callers. Its checks constrain tool arguments and request load; they are not a sandbox. In particular, `browser_eval` executes JavaScript in the active page context, not in Node.js. It can still access the page's data and act with the page's privileges.

- Navigation URL arguments allow only `http:`, `https:`, and `about:blank` by default. CDP endpoint arguments allow HTTP(S) and WS(S). Set `BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS=1` only if a trusted client needs additional URL schemes.
- Screenshot output paths must stay inside the server's working directory or the directory configured by `BLOODWRIGHT_MCP_OUTPUT_DIR`. The server checks the resolved parent directory for symlink escapes. Use an output directory that untrusted local users cannot modify.
- Tool arguments have per-field string length limits. The server rejects JSON-RPC lines over 1 MiB, batches over 32 requests, and new requests when 16 are already in flight.

## Browser subprocess environment

Bloodwright's JavaScript and Python launchers strip inherited environment variables with sensitive names, such as API keys, tokens, passwords, and credentials. Standard browser settings such as PATH, locale, display, and proxy variables are retained. Explicit caller-supplied environment overrides take precedence, so pass only trusted values. This name-based filter does not remove secrets embedded in otherwise retained values.

## Local daemon and CDP

- On Linux and macOS, the daemon uses a Unix socket set to `0600` in a runtime directory created with mode `0700`. It checks that the directory is owned by the current user and is not accessible to group or other users. The OS account is the trust boundary.
- On Windows, the daemon listens on `127.0.0.1` and requires a random bearer token on each request. It makes the current user the owner of its runtime directory, profile directory, and token metadata file, and replaces their inherited permissions with a protected ACL that grants access only to that user. Administrators and processes running as your account can still read the token.
- Direct CDP launches use a pipe where supported; when Bloodwright opens a direct CDP TCP listener, it binds only to `127.0.0.1` on an ephemeral port. Loopback binding does not authenticate other local processes: anyone who can reach the debugging endpoint can control the browser.

The direct SDK clients only accept a WebSocket discovery result on the same host and port as the HTTP(S) endpoint. If a trusted proxy advertises a different host or port, supply its trusted WebSocket URL explicitly. Playwright-compatible connections use Playwright's discovery behavior; supply only trusted endpoints and headers.
