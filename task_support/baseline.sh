#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
c++ -std=c++17 -O1 -Isrc src/CodeWriter.cpp src/Engine.cpp src/HLSLTokenizer.cpp src/HLSLParser.cpp src/HLSLTree.cpp src/HLSLGenerator.cpp src/GLSLGenerator.cpp task_support/baseline.cpp -o .task-build/baseline
.task-build/baseline
