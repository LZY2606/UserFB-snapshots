#!/bin/sh
set -eu
node --no-warnings --loader ./task_support/source-loader.mjs task_support/baseline.mjs
