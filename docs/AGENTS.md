# Use Bloodwright with agents

## Agent Skill

Install the [Bloodwright skill](../skills/bloodwright/SKILL.md) with the [`skills` CLI](https://skills.sh):

```sh
npx skills add raihankhan-rk/bloodwright --skill bloodwright
```

The skill drives the `bloodwright` command line and explains how to install it.

## MCP server

The server runs over stdio and needs Node.js 22.4+ and a CDP-compatible browser, but not Playwright. Without Playwright, use snapshot refs or CSS selectors. It requires a `bloodwright-core` release that includes `bloodwright mcp`; `0.1.0-alpha.0` does not. Add it to your MCP client:

```json
{
  "mcpServers": {
    "bloodwright": {
      "command": "npx",
      "args": ["-y", "--package=bloodwright-core", "bloodwright", "mcp"]
    }
  }
}
```

Keep `--package=bloodwright-core`: the unscoped `bloodwright` package on npm is a different project. Set `BLOODWRIGHT_BROWSER_PATH` in the server's `env` to choose a browser.

MCP navigation accepts only HTTP, HTTPS, and `about:blank` by default; CDP endpoints accept HTTP(S) and WS(S). Set `BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS=1` only for a trusted client that needs additional schemes. Screenshot output stays under the server's working directory unless you set `BLOODWRIGHT_MCP_OUTPUT_DIR` to a different directory. Use a directory that untrusted local users cannot modify. A request line can be at most 1 MiB, a batch can contain at most 32 requests, and the server rejects new requests when 16 are in flight.

Run the server only for trusted clients. URL and output-path checks are not a browser or OS sandbox; executable paths and CDP endpoints remain privileged configuration.

Blood Browser is preferred when installed. It uses unaudited TLS, so do not give it credentials; see the [security policy](../SECURITY.md).

## Registry listings

| Registry | Metadata |
| --- | --- |
| [Smithery](https://smithery.ai) | [`smithery.yaml`](../smithery.yaml) |
| [Glama](https://glama.ai/mcp/servers) | [`glama.json`](../glama.json) |
| [mcp.so](https://mcp.so) | No manifest file; submit the repository URL and the client configuration above. |
