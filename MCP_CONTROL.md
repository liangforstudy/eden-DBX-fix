# Eden MCP control endpoint

This downstream branch adds an opt-in automation endpoint used by
[`eden-mcp`](https://github.com/Leuconoe/eden-mcp).

The endpoint is disabled during ordinary Eden launches. It starts only when a launcher supplies
both a reserved `EDEN_MCP_PORT` and a random `EDEN_MCP_TOKEN`, binds to `127.0.0.1`, and authenticates
every newline-delimited JSON request. Protocol version 2 supports readiness, screen size, keyboard
and virtual-controller buttons, touch, native screenshots, update installation before base boot,
log flushing, and automation shutdown.

Build the Windows executable from a configured Clang build tree:

```powershell
cmake --build build-mcp-clang --target eden.exe --parallel 8
```

The matching MCP release and protocol documentation are available at:

- <https://github.com/Leuconoe/eden-mcp/releases/tag/v0.4.0>
- <https://github.com/Leuconoe/eden-mcp/blob/v0.4.0/docs/control-protocol.md>

This repository and the resulting Eden executable remain licensed under GPL-3.0-or-later. No
console keys, firmware, NAND data, game files, updates, saves, or screenshots are included.
