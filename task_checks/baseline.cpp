#include <cstdio>
#include <cassert>
#include "flatbuffers/flatbuffers.h"
struct Demo FLATBUFFERS_FINAL_CLASS : private flatbuffers::Table {
  enum { VT_VALUE = 4 };
  bool Verify(flatbuffers::Verifier &v) const {
    return VerifyTableStart(v) && VerifyField<int32_t>(v, VT_VALUE, 4) && v.EndTable();
  }
};
int main() {
  flatbuffers::FlatBufferBuilder f;
  const auto mark = f.StartTable();
  f.AddElement<int32_t>(4,42,0);
  f.Finish(flatbuffers::Offset<Demo>(f.EndTable(mark)));
  flatbuffers::Verifier v(f.GetBufferPointer(), f.GetSize());
  assert(v.VerifyBuffer<Demo>());
  std::puts("flatbuffers verified one generated table");
}
