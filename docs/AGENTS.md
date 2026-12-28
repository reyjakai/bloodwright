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

Blood Browser is preferred when installed. It uses unaudited TLS, so do not give it credentials; see the [security policy](../SECURITY.md).

## Registry listings

| Registry | Metadata |
| --- | --- |
| [Smithery](https://smithery.ai) | [`smithery.yaml`](../smithery.yaml) |
| [Glama](https://glama.ai/mcp/servers) | [`glama.json`](../glama.json) |
| [mcp.so](https://mcp.so) | No manifest file; submit the repository URL and the client configuration above. |
