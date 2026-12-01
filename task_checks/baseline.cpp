#include <cassert>
#include <cstdio>
#include <string_view>
#include "simdjson.h"
int main() {
  simdjson::ondemand::parser parser;
  simdjson::padded_string input(std::string_view(R"({"status":7,"mode":2})"));
  auto doc = parser.iterate(input);
  std::string_view key;
  unsigned count = 0;
  uint64_t sum = 0;
  for (auto field : doc.get_object()) {
    assert(field.unescaped_key().get(key) == simdjson::SUCCESS);
    uint64_t value = 0;
    assert(field.value().get_uint64().get(value) == simdjson::SUCCESS);
    assert(key == (count ? "mode" : "status"));
    sum += value;
    ++count;
  }
  assert(count == 2 && sum == 9);
  std::puts("simdjson walked two benign object fields in order");
}
