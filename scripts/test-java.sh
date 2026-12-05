#!/usr/bin/env bash
# Compile and run the dependency-free Java assertion suite.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
bash "$ROOT/scripts/build-java.sh"
java -cp "$ROOT/build/classes" com.quantlab.quantity.QuantitySelfTest
