#!/usr/bin/env bash
echo "--- env of script-spawned process ---"
env | sort
echo "--- ulimits ---"
ulimit -a
echo "--- pwd ---"
pwd
