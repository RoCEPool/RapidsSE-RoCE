#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CONFIG_PATH="${1:-$ROOT_DIR/configs/workspace-integration.simulation.json}"
python3 -m pip install "$ROOT_DIR"
python3 -m workspace_integration --config "$CONFIG_PATH" probe
printf '%s\n' "Workspace Integration installed. Real mode requires Coder, Kubernetes and Runtime Gateway."
