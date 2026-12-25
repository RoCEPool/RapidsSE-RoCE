#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
: "${KUBE_CONTEXT:?Set KUBE_CONTEXT}" "${DB_NAMESPACE:?Set DB_NAMESPACE}" "${DB_SERVICE:?Set DB_SERVICE}" "${DB_PORT:?Set DB_PORT}"
log=$(mktemp)
kubectl --context "$KUBE_CONTEXT" -n "$DB_NAMESPACE" port-forward --address 127.0.0.1 "service/$DB_SERVICE" ":$DB_PORT" >"$log" 2>&1 &
pid=$!
cleanup(){ kill "$pid" 2>/dev/null || true; rm -f "$log"; }
trap cleanup EXIT
for i in {1..100}; do
  port=$(sed -n 's/^Forwarding from 127\.0\.0\.1:\([0-9]*\) .*/\1/p' "$log" | head -1)
  if [[ -n "$port" ]]; then
    export RAPIDS_JDBC_URL="jdbc:se://127.0.0.1:$port"
    bash observe.sh "${1:-jdbc}"
    exit $?
  fi
  kill -0 "$pid" 2>/dev/null || break
  sleep .2
done
cat "$log" >&2
exit 1
