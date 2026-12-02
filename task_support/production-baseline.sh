#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
c++ -std=c++17 -O2 -Iinclude -x c++ -o "${TMPDIR}/robin-smoke" - <<\STDIN
#include <tsl/robin_map.h>
#include <sstream>
#include <cstdint>
#include <type_traits>
struct codec {
   std::stringstream stream;
   template<class T> typename std::enable_if<std::is_arithmetic<T>::value>::type operator()(const T& x) { stream.write(reinterpret_cast<const char*>(&x), sizeof x); }
   void operator()(const std::pair<int,int>& p) { (*this)(p.first); (*this)(p.second); }
   template<class T> typename std::enable_if<std::is_arithmetic<T>::value,T>::type operator()() { T x{}; stream.read(reinterpret_cast<char*>(&x), sizeof x); return x; }
   template<class T> typename std::enable_if<!std::is_arithmetic<T>::value,T>::type operator()() { auto a=(*this).operator()<int>(); auto b=(*this).operator()<int>(); return {a,b}; }
};
int main() {
    tsl::robin_map<int,int> table{{1,2},{3,4}};
    codec c; table.serialize(c);
    auto copy=decltype(table)::deserialize(c);
    return copy==table?0:1;
}
STDIN
"${TMPDIR}/robin-smoke"
printf '%s\n' 'TASK_BASELINE_PASSED'
