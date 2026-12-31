# Use Bloodwright with agents

## Agent Skill

Install the [Bloodwright skill](../skills/bloodwright/SKILL.md) with the [`skills` CLI](https://skills.sh):

```sh
npx skills add reyjakai/bloodwright --skill bloodwright
```

The skill drives the `bloodwright` command line and explains how to install it.

## MCP server

The recommended native binary (`v0.3.0`) runs over stdio with **zero Node.js runtime**, **~3 MB RAM**, and full 20-tool Playwright parity. Download `bloodwright.exe` (Windows x64) or `bloodwright-linux-x86_64` (Linux x64) from [GitHub Releases](https://github.com/reyjakai/bloodwright/releases/latest) and add it to your MCP client:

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

Set `BLOODWRIGHT_BROWSER_PATH` in the server's `env` to pin a specific browser executable.

MCP navigation accepts HTTP, HTTPS, `about:blank`, and `file://` URLs strictly contained inside `BLOODWRIGHT_MCP_OUTPUT_DIR` (default: server working directory, symlink-checked) by default; CDP endpoints accept HTTP(S), WS(S), and `"auto"` (which discovers a running local Chrome/Edge/Brave with remote debugging enabled and attaches to its default signed-in browser context without clobbering existing tabs). Set `BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS=1` only for a trusted client that needs additional schemes or out-of-workspace `file://` paths. Screenshot output stays under the server's working directory unless you set `BLOODWRIGHT_MCP_OUTPUT_DIR` to a different directory. Use a directory that untrusted local users cannot modify. A request line can be at most 1 MiB, a batch can contain at most 32 requests, and the server rejects new requests when 16 are in flight.

Run the server only for trusted clients. URL and output-path checks are not a browser or OS sandbox; executable paths and CDP endpoints remain privileged configuration.

Blood Browser is preferred when installed. It uses unaudited TLS, so do not give it credentials; see the [security policy](../SECURITY.md).

## Registry listings

| Registry | Metadata |
| --- | --- |
| [Smithery](https://smithery.ai) | [`smithery.yaml`](../smithery.yaml) |
| [Glama](https://glama.ai/mcp/servers) | [`glama.json`](../glama.json) |
| [mcp.so](https://mcp.so) | No manifest file; submit the repository URL and the client configuration above. |
