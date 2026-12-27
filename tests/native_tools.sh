#!/usr/bin/env bash
set -euo pipefail
cli=$1
plugin=$2
# The same binary must run with or without any installed modules.
CONCENTRATE_TOOL_DIR= "$cli" list | jq -e 'all(.[]; .name!="current_time")' >/dev/null
export CONCENTRATE_TOOL_DIR
CONCENTRATE_TOOL_DIR=$(dirname "$plugin")
"$cli" mcp <<'JSON' | jq -es '
    length==4 and .[0].result.serverInfo.name=="concentrate" and
    any(.[1].result.tools[]; .name=="current_time") and
    (.[2].result.content[0].text | endswith("Z")) and
    .[3].error.code == -32602' >/dev/null
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"current_time"}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"current_time","arguments":{"extra":true}}}
JSON
