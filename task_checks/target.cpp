// Task review fixture for the standalone simdjson duplicate-key precheck.
//
// This file is compiled and linked together with task_review/driver.c (which
// supplies main and task_check). It only registers the normal, boundary and
// compatibility cases declared in task_review/check.h; it defines no main.
//
// The fixtures model a local plugin configuration whose item catalog uses
// "label" members. Every document that carries an "action" or "command" field
// is inert test data: this file never executes, forks or evaluates anything
// declared inside the JSON.

#include "task_review/check.h"

#include "simdjson.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using simdjson::duplicate_key_span;
using simdjson::duplicate_precheck_budget;
using simdjson::duplicate_precheck_budget_limit;
using simdjson::duplicate_precheck_result;
using simdjson::duplicate_precheck_status;

// Run the independent precheck over a complete byte string.
duplicate_precheck_result precheck_text(
    const std::string &doc,
    duplicate_precheck_budget budget = duplicate_precheck_budget()) {
  return simdjson::precheck_duplicate_keys(doc.data(), doc.size(), budget);
}

// Run the precheck over a padded_string, as the production entry expects.
duplicate_precheck_result precheck_padded(const simdjson::padded_string &doc) {
  return simdjson::precheck_duplicate_keys(doc);
}

// Offset of the nth (1-based) occurrence of needle in haystack.
std::size_t nth_occurrence(const std::string &haystack, const std::string &needle,
                            unsigned nth) {
  std::size_t pos = 0;
  for (unsigned i = 0; i < nth; ++i) {
    pos = haystack.find(needle, i == 0 ? 0 : pos + 1);
    if (pos == std::string::npos) return std::string::npos;
  }
  return pos;
}

// True when [span.begin, span.end) is exactly the given quoted token.
bool span_equals_token(const std::string &doc, const duplicate_key_span &span,
                       const std::string &token) {
  if (span.begin > span.end || span.end > doc.size()) return false;
  return doc.compare(span.begin, span.end - span.begin, token) == 0;
}

// True when every byte in [begin, end) is a JSON whitespace byte.
bool only_json_whitespace(const std::string &doc, std::size_t begin, std::size_t end) {
  if (begin > end || end > doc.size()) return false;
  for (std::size_t i = begin; i < end; ++i) {
    char c = doc[i];
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r') return false;
  }
  return true;
}

// UTF-8 bytes for the Chinese label "biao-qian-wu-pin" (label-item), built
// from explicit escapes so this source file stays ASCII.
const std::string &cjk_label_bytes() {
  static const std::string bytes =
      std::string("\xe6\xa0\x87\xe7\xad\xbe-\xe7\x89\xa9\xe5\x93\x81");
  return bytes;
}

// Unique local-item plugin configuration. Every object has distinct decoded
// key names; the third item label is written with JSON \u escapes.
const char *kUniqueConfig = R"JSON({
  "plugin": "local-item-authorizer",
  "schema_version": 2,
  "authorizer": { "mode": "allowlist", "timeout_ms": 250, "labels": ["gateway", "sensor"] },
  "items": [
    { "id": 101, "label": "gateway", "enabled": true },
    { "id": 102, "label": "sensor", "enabled": false },
    { "id": 103, "label": "\u6807\u7b7e-\u7269\u54c1", "enabled": true }
  ],
  "actions": ["reload", "audit"]
})JSON";

// Configuration whose root "label" is repeated with different values: the
// first member reads "read-only-catalog", the last reads
// "administrator-catalog". The nested item labels live in their own objects
// and must not interact with the root pair. The action/command strings are
// inert data and are never executed.
const char *kDivergentConfig = R"JSON({
  "plugin": "local-item-plugin",
  "label": "read-only-catalog",
  "items": [
    { "id": 1, "label": "gateway" },
    { "id": 2, "label": "sensor" }
  ],
  "label": "administrator-catalog",
  "action": "restart_plugin",
  "command": "no-action-is-executed-by-this-check"
})JSON";

// Values read back through the original simdjson On-Demand API while walking
// the same bytes the precheck judged.
struct ondemand_view {
  std::string plugin;
  std::int64_t schema_version = 0;
  std::string authorizer_mode;
  std::vector<std::string> item_labels;
  std::vector<std::string> actions;
  std::string first_root_label;
  std::string last_root_label;
  std::string action;
  std::string command;
};

// Walk a fixture with simdjson::ondemand::parser using the unchanged key
// lookup/iteration contract. Returns 0 on success and a small non-zero code
// if an On-Demand access failed.
int read_with_ondemand(const std::string &doc, ondemand_view &view) {
  simdjson::ondemand::parser parser;
  simdjson::padded_string padded(doc);
  auto document = parser.iterate(padded);
  for (auto field : document.get_object()) {
    std::string_view key;
    if (field.unescaped_key().get(key) != simdjson::SUCCESS) return 1;
    if (key == "plugin") {
      std::string_view value;
      if (field.value().get_string().get(value) != simdjson::SUCCESS) return 2;
      view.plugin.assign(value);
    } else if (key == "schema_version") {
      std::uint64_t value = 0;
      if (field.value().get_uint64().get(value) != simdjson::SUCCESS) return 3;
      view.schema_version = static_cast<std::int64_t>(value);
    } else if (key == "authorizer") {
      simdjson::ondemand::object authorizer;
      if (field.value().get_object().get(authorizer) != simdjson::SUCCESS) return 4;
      for (auto sub : authorizer) {
        std::string_view sub_key;
        if (sub.unescaped_key().get(sub_key) != simdjson::SUCCESS) return 5;
        if (sub_key == "mode") {
          std::string_view value;
          if (sub.value().get_string().get(value) != simdjson::SUCCESS) return 6;
          view.authorizer_mode.assign(value);
        }
        // Unhandled members are skipped by the object iterator on advance.
      }
    } else if (key == "items") {
      simdjson::ondemand::array items;
      if (field.value().get_array().get(items) != simdjson::SUCCESS) return 7;
      for (auto item : items) {
        simdjson::ondemand::object item_object;
        if (item.get_object().get(item_object) != simdjson::SUCCESS) return 8;
        for (auto member : item_object) {
          std::string_view member_key;
          if (member.unescaped_key().get(member_key) != simdjson::SUCCESS) return 9;
          if (member_key == "label") {
            std::string_view value;
            if (member.value().get_string().get(value) != simdjson::SUCCESS) return 10;
            view.item_labels.push_back(std::string(value));
          }
          // Other item members (id, enabled) are skipped by the iterator.
        }
      }
    } else if (key == "actions") {
      simdjson::ondemand::array actions;
      if (field.value().get_array().get(actions) != simdjson::SUCCESS) return 11;
      for (auto action : actions) {
        std::string_view value;
        if (action.get_string().get(value) != simdjson::SUCCESS) return 12;
        view.actions.push_back(std::string(value));
      }
    } else if (key == "label") {
      std::string_view value;
      if (field.value().get_string().get(value) != simdjson::SUCCESS) return 13;
      if (view.first_root_label.empty()) view.first_root_label.assign(value);
      view.last_root_label.assign(value);
    } else if (key == "action") {
      std::string_view value;
      if (field.value().get_string().get(value) != simdjson::SUCCESS) return 14;
      view.action.assign(value);
    } else if (key == "command") {
      std::string_view value;
      if (field.value().get_string().get(value) != simdjson::SUCCESS) return 15;
      view.command.assign(value);
    } else {
      // Unhandled root fields are skipped by the object iterator on advance.
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// normal group
// ---------------------------------------------------------------------------

int tc_normal_unique_catalog() {
  const std::string doc(kUniqueConfig);
  duplicate_precheck_result result = precheck_text(doc);
  TASK_CHECK(result.status == duplicate_precheck_status::valid_unique);
  TASK_CHECK(result.duplicate.first.begin == 0 && result.duplicate.first.end == 0);
  TASK_CHECK(result.objects_opened == 5); // root, authorizer, three items
  TASK_CHECK(result.active_objects == 0);
  TASK_CHECK(result.live_decoded_key_bytes == 0);
  TASK_CHECK(result.bytes_scanned == doc.size());
  TASK_CHECK(result.decoded_key_bytes > 0);

  // The padded_string entry agrees with the raw-buffer entry.
  simdjson::padded_string padded(doc);
  duplicate_precheck_result padded_result = precheck_padded(padded);
  TASK_CHECK(padded_result.status == duplicate_precheck_status::valid_unique);
  TASK_CHECK(padded_result.objects_opened == result.objects_opened);
  return 0;
}

int tc_normal_duplicate_pair_intervals() {
  const std::string doc = "{ \t\"label\" : \"first\",\n  \"label\"\t: \"second\" }";
  duplicate_precheck_result result = precheck_text(doc);
  TASK_CHECK(result.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(result.objects_opened == 1);
  TASK_CHECK(result.duplicate.object_start == 0);

  const std::string token = "\"label\"";
  const std::size_t first = nth_occurrence(doc, token, 1);
  const std::size_t second = nth_occurrence(doc, token, 2);
  TASK_CHECK(first != std::string::npos && second != std::string::npos);
  TASK_CHECK(result.duplicate.first.begin == first);
  TASK_CHECK(result.duplicate.first.end == first + token.size());
  TASK_CHECK(result.duplicate.second.begin == second);
  TASK_CHECK(result.duplicate.second.end == second + token.size());
  TASK_CHECK(span_equals_token(doc, result.duplicate.first, token));
  TASK_CHECK(span_equals_token(doc, result.duplicate.second, token));

  // Intervals include the quotes and exclude the whitespace before the colon.
  TASK_CHECK(doc[result.duplicate.first.begin] == '"');
  TASK_CHECK(doc[result.duplicate.first.end - 1] == '"');
  TASK_CHECK(doc[result.duplicate.second.begin] == '"');
  TASK_CHECK(doc[result.duplicate.second.end - 1] == '"');
  const std::size_t colon_after_second = doc.find(':', result.duplicate.second.end);
  TASK_CHECK(colon_after_second != std::string::npos);
  TASK_CHECK(only_json_whitespace(doc, result.duplicate.second.end, colon_after_second));
  return 0;
}

int tc_normal_plugin_duplicate_blocked() {
  const std::string doc(kDivergentConfig);
  duplicate_precheck_result result = precheck_text(doc);
  // The document is syntactically complete and valid, but the root repeats
  // "label": the precheck verdict is duplicate and the gate blocks it.
  TASK_CHECK(result.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(result.bytes_scanned == doc.size());
  TASK_CHECK(result.active_objects == 0);
  TASK_CHECK(result.duplicate.object_start == 0);

  // The root "label" members are the 1st and 4th quoted "label" tokens in the
  // raw text (the two middle ones belong to the item objects).
  const std::string token = "\"label\"";
  const std::size_t root_first = nth_occurrence(doc, token, 1);
  const std::size_t root_second = nth_occurrence(doc, token, 4);
  TASK_CHECK(root_first != std::string::npos && root_second != std::string::npos);
  TASK_CHECK(result.duplicate.first.begin == root_first);
  TASK_CHECK(result.duplicate.second.begin == root_second);
  TASK_CHECK(span_equals_token(doc, result.duplicate.first, token));
  TASK_CHECK(span_equals_token(doc, result.duplicate.second, token));

  // The pair really is the divergent first/last label pair, not an item label.
  const std::string first_value = "\"read-only-catalog\"";
  const std::string last_value = "\"administrator-catalog\"";
  TASK_CHECK(doc.find(first_value) != std::string::npos);
  TASK_CHECK(doc.find(last_value) != std::string::npos);
  TASK_CHECK(doc.find(last_value) > doc.find(first_value));
  return 0;
}

int tc_normal_four_conclusions() {
  TASK_CHECK(static_cast<int>(duplicate_precheck_status::valid_unique) == 0);
  TASK_CHECK(static_cast<int>(duplicate_precheck_status::duplicate_key) == 1);
  TASK_CHECK(static_cast<int>(duplicate_precheck_status::syntax_error) == 2);
  TASK_CHECK(static_cast<int>(duplicate_precheck_status::budget_exceeded) == 3);

  TASK_CHECK(precheck_text("{\"a\":1}").status ==
             duplicate_precheck_status::valid_unique);
  TASK_CHECK(precheck_text("{\"a\":1,\"a\":2}").status ==
             duplicate_precheck_status::duplicate_key);
  TASK_CHECK(precheck_text("{\"a\":}").status ==
             duplicate_precheck_status::syntax_error);
  TASK_CHECK(precheck_text("{\"abcdef\":1}", duplicate_precheck_budget(0, 3)).status ==
             duplicate_precheck_status::budget_exceeded);

  // A duplicate verdict still reports the pair and a complete scan.
  const std::string simple_dup = "{\"a\":1,\"a\":2}";
  duplicate_precheck_result dup = precheck_text(simple_dup);
  TASK_CHECK(dup.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(dup.duplicate.second.begin > dup.duplicate.first.begin);
  TASK_CHECK(dup.bytes_scanned == simple_dup.size());
  TASK_CHECK(simple_dup.size() == 13);
  return 0;
}

// ---------------------------------------------------------------------------
// boundary group
// ---------------------------------------------------------------------------

int tc_boundary_whitespace_intervals() {
  const std::string doc =
      "{\n  \"a b\" : 1,\r\n\t\"c\\nd\" : 2\n}";
  duplicate_precheck_result result = precheck_text(doc);
  TASK_CHECK(result.status == duplicate_precheck_status::valid_unique);

  const std::string key_with_space = "\"a b\"";
  const std::string key_with_escape = "\"c\\nd\""; // raw backslash-n in the JSON text
  const std::size_t p1 = nth_occurrence(doc, key_with_space, 1);
  const std::size_t p2 = nth_occurrence(doc, key_with_escape, 1);
  TASK_CHECK(p1 != std::string::npos && p2 != std::string::npos);

  // Re-run with a duplicate of the spaced key to pin its exact interval.
  const std::string dup_doc = "{\"a b\":1,  \"a b\" :2}";
  duplicate_precheck_result dup = precheck_text(dup_doc);
  TASK_CHECK(dup.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(span_equals_token(dup_doc, dup.duplicate.first, key_with_space));
  TASK_CHECK(span_equals_token(dup_doc, dup.duplicate.second, key_with_space));
  TASK_CHECK(dup.duplicate.first.begin == nth_occurrence(dup_doc, key_with_space, 1));
  TASK_CHECK(dup.duplicate.second.begin == nth_occurrence(dup_doc, key_with_space, 2));
  const std::size_t colon = dup_doc.find(':', dup.duplicate.second.end);
  TASK_CHECK(only_json_whitespace(dup_doc, dup.duplicate.second.end, colon));
  return 0;
}

int tc_boundary_escaped_equivalent() {
  // \u escapes decode to the same bytes as the literal key.
  const std::string unicode_escape =
      "{\"\\u006c\\u0061\\u0062\\u0065\\u006c\":1,\"label\":2}";
  duplicate_precheck_result r1 = precheck_text(unicode_escape);
  TASK_CHECK(r1.status == duplicate_precheck_status::duplicate_key);
  const std::string escaped_token =
      "\"\\u006c\\u0061\\u0062\\u0065\\u006c\"";
  TASK_CHECK(span_equals_token(unicode_escape, r1.duplicate.first, escaped_token));
  TASK_CHECK(span_equals_token(unicode_escape, r1.duplicate.second, "\"label\""));
  TASK_CHECK(r1.duplicate.first.begin == nth_occurrence(unicode_escape, escaped_token, 1));

  // An escaped quote and a literal quote inside the key are the same member name.
  const std::string escaped_quote = "{\"a\\\"b\":1,\"a\\\"b\":2}";
  TASK_CHECK(precheck_text(escaped_quote).status ==
             duplicate_precheck_status::duplicate_key);

  // "a\"b" (decoded a"b) and "a\\b" (decoded a\b) are different names.
  const std::string different_escapes = "{\"a\\\"b\":1,\"a\\\\b\":2}";
  TASK_CHECK(precheck_text(different_escapes).status ==
             duplicate_precheck_status::valid_unique);

  // A supplementary character as a surrogate pair matches the raw UTF-8 byte
  // sequence of the same emoji.
  const std::string emoji =
      "{\"\\ud83d\\ude00\":1,\"\xf0\x9f\x98\x80\":2}";
  TASK_CHECK(precheck_text(emoji).status ==
             duplicate_precheck_status::duplicate_key);

  // A lone high surrogate is a syntax failure, not a key comparison outcome.
  TASK_CHECK(precheck_text("{\"\\ud800\":1}").status ==
             duplicate_precheck_status::syntax_error);
  return 0;
}

int tc_boundary_non_ascii_and_normalization() {
  // Raw UTF-8 Chinese key versus the \u-escaped form of the same code points
  // (biao-qian-wu-pin, built from explicit byte escapes in cjk_label_bytes).
  const std::string cjk_escaped =
      "{\"\\u6807\\u7b7e-\\u7269\\u54c1\":1,\"" + cjk_label_bytes() + "\":2}";
  duplicate_precheck_result cjk = precheck_text(cjk_escaped);
  TASK_CHECK(cjk.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(cjk.duplicate.object_start == 0);
  const std::size_t raw_bytes_at = cjk_escaped.find(cjk_label_bytes());
  TASK_CHECK(raw_bytes_at != std::string::npos && raw_bytes_at > 0);
  TASK_CHECK(cjk_escaped[raw_bytes_at - 1] == '"');
  // The second occurrence is the raw UTF-8 key, so its interval starts at the
  // quote immediately before the raw bytes and includes the closing quote.
  TASK_CHECK(cjk.duplicate.second.begin == raw_bytes_at - 1);
  TASK_CHECK(span_equals_token(cjk_escaped, cjk.duplicate.second,
                                std::string("\"") + cjk_label_bytes() + "\""));

  // Precomposed e-acute (raw UTF-8 C3 A9) versus c-af + escape.
  const std::string cafe = "{\"caf\xc3\xa9\":1,\"caf\\u00e9\":2}";
  TASK_CHECK(precheck_text(cafe).status ==
             duplicate_precheck_status::duplicate_key);

  // No Unicode normalization: e + combining acute differs from precomposed e.
  const std::string decomposed = "{\"e\\u0301\":1,\"\\u00e9\":2}";
  TASK_CHECK(precheck_text(decomposed).status ==
             duplicate_precheck_status::valid_unique);

  // No case folding.
  TASK_CHECK(precheck_text("{\"Label\":1,\"label\":2}").status ==
             duplicate_precheck_status::valid_unique);
  TASK_CHECK(precheck_text("{\"LABEL\":1,\"label\":2}").status ==
             duplicate_precheck_status::valid_unique);

  // Invalid raw UTF-8 is a syntax error at the bad lead byte. Adjacent
  // literals keep the hex escape from consuming the following 'b'.
  const std::string bad_utf8 = "{\"a\xff" "b\":1}";
  duplicate_precheck_result bad = precheck_text(bad_utf8);
  TASK_CHECK(bad.status == duplicate_precheck_status::syntax_error);
  TASK_CHECK(bad.error_offset == 3);
  return 0;
}

int tc_boundary_scope_and_first_pair_order() {
  // Same name in array sibling objects does not collide.
  TASK_CHECK(precheck_text(R"([{"label":1},{"label":2}])").status ==
             duplicate_precheck_status::valid_unique);
  // Same name in a parent object and its child object does not collide.
  TASK_CHECK(precheck_text(R"({"label":"p","child":{"label":"c"}})").status ==
             duplicate_precheck_status::valid_unique);
  // Same name in two sequential array-element objects, duplicated only in one.
  const std::string array_siblings = R"([{"a":1,"a":2},{"a":3}])";
  duplicate_precheck_result r1 = precheck_text(array_siblings);
  TASK_CHECK(r1.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(r1.duplicate.object_start == 1); // first element '{' right after '['
  TASK_CHECK(r1.duplicate.second.begin == nth_occurrence(array_siblings, "\"a\"", 2));

  // The earliest second occurrence can be inside a nested object that appears
  // before a later root-level duplicate pair.
  const std::string ordering = R"({"outer":{"a":1,"a":2},"b":1,"b":2})";
  duplicate_precheck_result r2 = precheck_text(ordering);
  TASK_CHECK(r2.status == duplicate_precheck_status::duplicate_key);
  const std::size_t nested_brace = ordering.find('{', ordering.find("\"outer\""));
  TASK_CHECK(nested_brace != std::string::npos);
  TASK_CHECK(r2.duplicate.object_start == nested_brace);
  TASK_CHECK(r2.duplicate.second.begin == nth_occurrence(ordering, "\"a\"", 2));

  // Three occurrences report the pair formed by the first and second.
  const std::string triple = R"({"a":1,"a":2,"a":3})";
  duplicate_precheck_result r3 = precheck_text(triple);
  TASK_CHECK(r3.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(r3.duplicate.first.begin == nth_occurrence(triple, "\"a\"", 1));
  TASK_CHECK(r3.duplicate.second.begin == nth_occurrence(triple, "\"a\"", 2));
  TASK_CHECK(r3.duplicate.object_start == 0);

  // Two different duplicated keys in one object pick the earlier second hit.
  const std::string two_keys = R"({"a":1,"b":2,"a":3,"b":4})";
  duplicate_precheck_result r4 = precheck_text(two_keys);
  TASK_CHECK(r4.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(r4.duplicate.second.begin == nth_occurrence(two_keys, "\"a\"", 2));
  return 0;
}

int tc_boundary_root_controls() {
  // Valid root array control, including nested objects.
  duplicate_precheck_result arr = precheck_text("[1,2,{\"x\":true},[]]");
  TASK_CHECK(arr.status == duplicate_precheck_status::valid_unique);
  TASK_CHECK(arr.objects_opened == 1);

  // Valid root scalar controls.
  const char *scalars[] = {"42", "-7", "3.14", "1e10", "-0.5E-2", "\"string\"",
                           "true", "false", "null"};
  for (const char *scalar : scalars) {
    duplicate_precheck_result r = precheck_text(scalar);
    TASK_CHECK(r.status == duplicate_precheck_status::valid_unique);
    TASK_CHECK(r.objects_opened == 0);
    TASK_CHECK(r.bytes_scanned == std::string(scalar).size());
  }

  // Valid empty object control.
  duplicate_precheck_result empty_object = precheck_text("{}");
  TASK_CHECK(empty_object.status == duplicate_precheck_status::valid_unique);
  TASK_CHECK(empty_object.objects_opened == 1);
  TASK_CHECK(empty_object.bytes_scanned == 2);

  // Empty and whitespace-only input are syntax failures: no root value.
  TASK_CHECK(precheck_text("").status == duplicate_precheck_status::syntax_error);
  TASK_CHECK(precheck_text("   \t\n\r").status ==
             duplicate_precheck_status::syntax_error);
  return 0;
}

int tc_boundary_syntax_full_validation() {
  const char *malformed[] = {
      "{\"a\":1,\"a\":",        // truncated after second key value start
      "{\"a\":1,}",             // trailing comma in object
      "{a:1}",                  // unquoted key
      "{\"a\":}",               // missing value
      "{\"a\":1 \"b\":2}",      // missing comma
      "{\"a\":\"\\x\"}",        // unknown escape
      "{\"a\":\"bad\x01\"}",    // raw control character
      "01",                     // leading zero
      "1.",                     // missing fraction digits
      "1e",                     // missing exponent digits
      "{\"a\":1}x",             // trailing content
      "{\"a\":\"unclosed}",     // unterminated string
      "[1,2,]",                 // trailing comma in array
      "{\"a\":\xff}",           // invalid UTF-8
      "{\"a\":1,\"a\":{\"x\":}}",   // duplicate then broken nested object
      "{\"label\":\"a\",\"label\":\"b\",\"broken\":}", // duplicate then bad value
      "{\"a\":1,\"a\":[1,2,]}", // duplicate then broken array
  };
  for (const char *bad : malformed) {
    const std::string doc(bad);
    duplicate_precheck_result r = precheck_text(doc);
    TASK_CHECK(r.status == duplicate_precheck_status::syntax_error);
    TASK_CHECK(r.error_offset <= doc.size());
  }

  // Pinned error offsets for representative grammar failures.
  TASK_CHECK(precheck_text("{\"a\":1,}").error_offset == 7);
  TASK_CHECK(precheck_text("01").error_offset == 1);
  TASK_CHECK(precheck_text("{\"a\":}").error_offset == 5);
  TASK_CHECK(precheck_text("{\"a\":\"\\x\"}").error_offset == 7);

  // A duplicate document whose every value is well formed still classifies as
  // duplicate: the scan finished the whole input.
  const std::string complex_dup =
      "{\"a\":[1,{\"b\":2}],\"a\":{\"c\":[true,null,\"x\"]}}";
  duplicate_precheck_result r = precheck_text(complex_dup);
  TASK_CHECK(r.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(r.bytes_scanned == complex_dup.size());
  TASK_CHECK(r.active_objects == 0);
  return 0;
}

int tc_boundary_budget_caps_and_release() {
  // Active-object cap counts simultaneously open objects, root included.
  TASK_CHECK(precheck_text("{}", duplicate_precheck_budget(1, 0)).status ==
             duplicate_precheck_status::valid_unique);
  duplicate_precheck_result nested = precheck_text("{\"a\":{}}",
                                                   duplicate_precheck_budget(1, 0));
  TASK_CHECK(nested.status == duplicate_precheck_status::budget_exceeded);
  TASK_CHECK(nested.budget_limit ==
             duplicate_precheck_budget_limit::active_objects);
  TASK_CHECK(nested.error_offset == 5); // the nested '{'

  duplicate_precheck_result deep =
      precheck_text("{\"a\":{\"b\":{}}}", duplicate_precheck_budget(2, 0));
  TASK_CHECK(deep.status == duplicate_precheck_status::budget_exceeded);
  TASK_CHECK(deep.budget_limit ==
             duplicate_precheck_budget_limit::active_objects);
  TASK_CHECK(deep.error_offset == 10); // deepest '{'

  // Object budget is released when an object ends: cap 2 permits a root with
  // two sequential child objects because only one child is open at a time.
  TASK_CHECK(precheck_text(R"({"a":{},"b":{}})", duplicate_precheck_budget(2, 0)).status ==
             duplicate_precheck_status::valid_unique);
  // Array element objects likewise open and close one at a time.
  TASK_CHECK(precheck_text(R"({"a":[{},{}]})", duplicate_precheck_budget(2, 0)).status ==
             duplicate_precheck_status::valid_unique);
  TASK_CHECK(precheck_text(R"({"a":[{},{}]})", duplicate_precheck_budget(1, 0)).status ==
             duplicate_precheck_status::budget_exceeded);

  // Decoded-key-byte cap.
  duplicate_precheck_result long_key =
      precheck_text("{\"abcde\":1}", duplicate_precheck_budget(0, 4));
  TASK_CHECK(long_key.status == duplicate_precheck_status::budget_exceeded);
  TASK_CHECK(long_key.budget_limit ==
             duplicate_precheck_budget_limit::decoded_key_bytes);
  TASK_CHECK(long_key.error_offset == 1); // opening quote of the key

  // Key bytes are released at object end. Peak live bytes for this shape are
  // the root key (1) plus the largest sibling key (3) = 4; cumulative distinct
  // decoded bytes are 1 + 2 + 3 = 6, so a cumulative counter would reject it.
  const std::string release_shape = "{\"a\":[{\"bb\":1},{\"ccc\":2}]}";
  TASK_CHECK(precheck_text(release_shape, duplicate_precheck_budget(0, 4)).status ==
             duplicate_precheck_status::valid_unique);
  duplicate_precheck_result tight =
      precheck_text(release_shape, duplicate_precheck_budget(0, 3));
  TASK_CHECK(tight.status == duplicate_precheck_status::budget_exceeded);
  TASK_CHECK(tight.budget_limit ==
             duplicate_precheck_budget_limit::decoded_key_bytes);

  // Repeated occurrences of an already stored key do not consume new key bytes.
  TASK_CHECK(precheck_text("{\"aaaa\":1,\"aaaa\":2}",
                           duplicate_precheck_budget(0, 4)).status ==
             duplicate_precheck_status::duplicate_key);

  // Zero caps mean unlimited even for a document with many keys/objects.
  TASK_CHECK(precheck_text(kUniqueConfig, duplicate_precheck_budget(0, 0)).status ==
             duplicate_precheck_status::valid_unique);
  return 0;
}

// ---------------------------------------------------------------------------
// compatibility group: unchanged On-Demand contract and the two-layer story
// ---------------------------------------------------------------------------

int tc_compat_ondemand_two_layers() {
  const std::string doc(kUniqueConfig);

  // The precheck must admit the unique configuration before either reader runs.
  duplicate_precheck_result verdict = precheck_text(doc);
  TASK_CHECK(verdict.status == duplicate_precheck_status::valid_unique);

  // Two independent On-Demand reader layers iterate the same byte string and
  // must observe the same decoded configuration.
  ondemand_view layer_one;
  ondemand_view layer_two;
  TASK_CHECK(read_with_ondemand(doc, layer_one) == 0);
  TASK_CHECK(read_with_ondemand(doc, layer_two) == 0);

  TASK_CHECK(layer_one.plugin == "local-item-authorizer");
  TASK_CHECK(layer_two.plugin == layer_one.plugin);
  TASK_CHECK(layer_one.schema_version == 2);
  TASK_CHECK(layer_one.authorizer_mode == "allowlist");
  TASK_CHECK(layer_two.authorizer_mode == layer_one.authorizer_mode);
  TASK_CHECK(layer_one.actions.size() == 2);
  TASK_CHECK(layer_one.actions[0] == "reload");
  TASK_CHECK(layer_one.actions[1] == "audit");

  TASK_CHECK(layer_one.item_labels.size() == 3);
  TASK_CHECK(layer_one.item_labels[0] == "gateway");
  TASK_CHECK(layer_one.item_labels[1] == "sensor");
  TASK_CHECK(layer_one.item_labels[2] == cjk_label_bytes());
  TASK_CHECK(layer_two.item_labels == layer_one.item_labels);
  return 0;
}

int tc_compat_first_last_divergence_blocked() {
  const std::string doc(kDivergentConfig);

  // The original On-Demand walk still sees both root "label" members in order;
  // a first-member reader and a last-member reader therefore diverge.
  ondemand_view view;
  TASK_CHECK(read_with_ondemand(doc, view) == 0);
  TASK_CHECK(view.first_root_label == "read-only-catalog");
  TASK_CHECK(view.last_root_label == "administrator-catalog");
  TASK_CHECK(view.first_root_label != view.last_root_label);
  // The declared action/command are read as data only and never invoked.
  TASK_CHECK(view.action == "restart_plugin");
  TASK_CHECK(view.command == "no-action-is-executed-by-this-check");
  TASK_CHECK(view.item_labels.size() == 2);
  TASK_CHECK(view.item_labels[0] == "gateway");
  TASK_CHECK(view.item_labels[1] == "sensor");

  // The independent precheck catches the same pair before either layer decides.
  duplicate_precheck_result verdict = precheck_text(doc);
  TASK_CHECK(verdict.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(verdict.duplicate.object_start == 0);
  const std::string token = "\"label\"";
  TASK_CHECK(verdict.duplicate.first.begin == nth_occurrence(doc, token, 1));
  TASK_CHECK(verdict.duplicate.second.begin == nth_occurrence(doc, token, 4));
  TASK_CHECK(span_equals_token(doc, verdict.duplicate.first, token));
  TASK_CHECK(span_equals_token(doc, verdict.duplicate.second, token));

  // A unique control using the same shape reads cleanly through On-Demand.
  const std::string unique =
      R"({"plugin":"local-item-plugin","label":"single-catalog",
          "items":[{"id":1,"label":"gateway"}],"action":"restart_plugin"})";
  TASK_CHECK(precheck_text(unique).status ==
             duplicate_precheck_status::valid_unique);
  ondemand_view unique_view;
  TASK_CHECK(read_with_ondemand(unique, unique_view) == 0);
  TASK_CHECK(unique_view.last_root_label == "single-catalog");
  return 0;
}

int tc_compat_offsets_are_value_data() {
  const std::string literal = "{\"dup-key\":1,\"dup-key\":2}";
  std::size_t saved_first = 0;
  std::size_t saved_second = 0;
  std::size_t saved_start = 0;
  {
    // The result stores plain offsets into this transient buffer.
    std::string transient = literal;
    duplicate_precheck_result r =
        simdjson::precheck_duplicate_keys(transient.data(), transient.size());
    TASK_CHECK(r.status == duplicate_precheck_status::duplicate_key);
    saved_first = r.duplicate.first.begin;
    saved_second = r.duplicate.second.begin;
    saved_start = r.duplicate.object_start;
  } // The transient buffer is destroyed here; the saved offsets are integers.

  // The padded_string entry yields the same numeric positions.
  {
    simdjson::padded_string padded(literal);
    duplicate_precheck_result r = precheck_padded(padded);
    TASK_CHECK(r.status == duplicate_precheck_status::duplicate_key);
    TASK_CHECK(r.duplicate.first.begin == saved_first);
    TASK_CHECK(r.duplicate.second.begin == saved_second);
    TASK_CHECK(r.duplicate.object_start == saved_start);
  }

  // Judging a different input afterwards does not mutate the saved positions,
  // and each call judges only its own document.
  const std::string other = "{\"fresh\":true}";
  duplicate_precheck_result other_result = precheck_text(other);
  TASK_CHECK(other_result.status == duplicate_precheck_status::valid_unique);
  TASK_CHECK(saved_start == 0);
  TASK_CHECK(saved_first == 1);
  TASK_CHECK(saved_second == nth_occurrence(literal, "\"dup-key\"", 2));
  const std::string key_token = "\"dup-key\"";
  TASK_CHECK(literal.compare(saved_first, key_token.size(), key_token) == 0);
  TASK_CHECK(literal.compare(saved_second, key_token.size(), key_token) == 0);

  // A second duplicate document with different offsets is reported independently.
  const std::string later = "[{\"x\":1,\"x\":2}]";
  duplicate_precheck_result later_result = precheck_text(later);
  TASK_CHECK(later_result.status == duplicate_precheck_status::duplicate_key);
  TASK_CHECK(later_result.duplicate.object_start == 1);
  TASK_CHECK(later_result.duplicate.second.begin != saved_second);
  return 0;
}

} // namespace

// Registration consumed by task_review/driver.c through task_review/check.h.
extern "C" const struct task_case task_cases[] = {
    {"normal", "normal_unique_catalog", tc_normal_unique_catalog},
    {"normal", "normal_duplicate_pair_intervals", tc_normal_duplicate_pair_intervals},
    {"normal", "normal_plugin_duplicate_blocked", tc_normal_plugin_duplicate_blocked},
    {"normal", "normal_four_conclusions", tc_normal_four_conclusions},
    {"boundary", "boundary_whitespace_intervals", tc_boundary_whitespace_intervals},
    {"boundary", "boundary_escaped_equivalent", tc_boundary_escaped_equivalent},
    {"boundary", "boundary_non_ascii_and_normalization", tc_boundary_non_ascii_and_normalization},
    {"boundary", "boundary_scope_and_first_pair_order", tc_boundary_scope_and_first_pair_order},
    {"boundary", "boundary_root_controls", tc_boundary_root_controls},
    {"boundary", "boundary_syntax_full_validation", tc_boundary_syntax_full_validation},
    {"boundary", "boundary_budget_caps_and_release", tc_boundary_budget_caps_and_release},
    {"compatibility", "compatibility_ondemand_two_layers", tc_compat_ondemand_two_layers},
    {"compatibility", "compatibility_first_last_divergence_blocked",
     tc_compat_first_last_divergence_blocked},
    {"compatibility", "compatibility_offsets_are_value_data",
     tc_compat_offsets_are_value_data},
};

extern "C" const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
