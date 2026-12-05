#!/usr/bin/env bash
# Build and start the local quantity service + demo page (JDK HttpServer, no dependencies).
# Default URL: http://127.0.0.1:8080/settings.html
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
bash "$ROOT/scripts/build-java.sh"
PORT="${PORT:-8080}"
echo "Starting QuantityServer on http://127.0.0.1:${PORT}/settings.html (Ctrl-C to stop)"
exec java -Dfile.encoding=UTF-8 -cp "$ROOT/build/classes" \
  com.quantlab.quantity.QuantityServer --port "$PORT" \
  --webroot "$ROOT/src/web" --jsroot "$ROOT/src/js" "$@"
