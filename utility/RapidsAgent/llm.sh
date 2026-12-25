#!/usr/bin/env bash
# Model gateway: records each model call of this agent. ./llm.sh jdbc|sqlite [--port 8793]
set -eu
cd "$(dirname "$0")"
exec python3 -m agent_memory.llm_gateway "$@"
