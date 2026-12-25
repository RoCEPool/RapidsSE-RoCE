#!/usr/bin/env bash
# Ask a model about the agents: ./ask.sh --provider qwen|deepseek|local [--admin] demo|jdbc "question"
set -eu
cd "$(dirname "$0")"
exec python3 -m agent_memory.ask "$@"
