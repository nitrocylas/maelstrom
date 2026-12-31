# AI connections (MCP)

Any AI app that speaks MCP (Model Context Protocol) can use Maelstrom while it is open: read the
printers and the open project, change process and printer settings, slice, and save a copy.
Switch it off in Preferences, "Let AI apps on this PC connect" (needs a restart).

Only programs on this PC get in. Maelstrom listens on `127.0.0.1` and wants a key that it keeps in
`%APPDATA%\Maelstrom\mcp.json` with the port. Web pages are turned away even from this PC.

## What it can do

| Tool | Asks you first |
|---|---|
| `get_overview`, `list_printers`, `find_settings`, `get_settings`, `get_slice_result` | no, they only look |
| `set_settings` (process and printer settings of the open project, nothing saved) | no |
| `slice`, `save_copy` (a new file, never over one that exists) | no |
| `send_to_printers` | the plate waits on the Fleet tab until you press Send |
| `control_print` (pause, resume, cancel), `set_slot` | yes, a Yes/No box in Maelstrom |

Filament settings can't be changed from an AI yet.

A Yes only counts for the print the box named. When that one is over, or the AI gave up waiting (10 minutes),
Maelstrom says so and sends nothing. `slice` is refused while another plate is being sliced, and nothing changes
while a project is being opened.

## Connecting an AI app

Apps that start a program (Claude Desktop, Claude Code, Cursor, LM Studio, most others):

```json
{
  "mcpServers": {
    "maelstrom": { "command": "C:\\Maelstrom\\maelstrom-mcp.exe" }
  }
}
```

Use the folder Maelstrom is in. Claude Code: `claude mcp add maelstrom -- "C:\Maelstrom\maelstrom-mcp.exe"`

`maelstrom-mcp.exe` reads the port and the key from `mcp.json` itself, so nothing secret goes in the
app's settings, and it keeps working when Maelstrom restarts. `--data-dir <folder>` points it at another
data folder.

Apps that connect to a URL instead use the `url` from `mcp.json` (`http://127.0.0.1:13619/mcp`) with the
header `Authorization: Bearer <token>` from the same file.

## How it is built

- `GUI/Mcp/McpServer` listens (streamable HTTP, one JSON answer per POST, no event streams).
- `GUI/Mcp/McpProtocol` handles MCP and decides who gets in. Tested in `tests/slic3rutils/test_mcp.cpp`.
- `GUI/Mcp/McpTools` does the work on the UI thread; `GUI/Mcp/McpHost` starts it with the app.
- `src/maelstrom_mcp.cpp` is the stdio helper. `tools/check_mcp.py` tries everything against the hidden copy.
