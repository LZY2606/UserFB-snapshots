#!/usr/bin/env bash
# Build (if needed) and start the local editor on 127.0.0.1:8080.
# Override with: PORT=9000 DATA_FILE=/path/state.json ./run.sh
set -euo pipefail
cd "$(dirname "$0")"
if [ ! -d build/classes ] || [ -n "$(find server/src/main/java -name '*.java' -newer build/classes -print -quit)" ]; then
  ./build.sh
fi
PORT="${PORT:-8080}"
DATA_FILE="${DATA_FILE:-data/app-state.json}"
exec java -cp build/classes com.example.ct.Main "$PORT" "$DATA_FILE" web
