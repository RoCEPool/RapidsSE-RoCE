#!/usr/bin/env bash
# MCP server (stdio) for the agent observer: ./mcp.sh demo|jdbc [--admin]
set -eu
cd "$(dirname "$0")"
exec python3 -m agent_memory.mcp "$@"
