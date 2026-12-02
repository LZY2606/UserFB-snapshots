// Local oracle helper (not a deliverable): includes the test TU to reuse
// its stream builders, writes the key scenario streams to .task-build/dump,
// and provides a task_check stub so it links without task_support/driver.o.
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "test/native/test_ref_list_reordering.cpp"

int task_check(int value, const char*, const char*, int) { return value; }

namespace {
void writeFile(const char* path, const std::vector<uint8_t>& data) {
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(data.data()), (std::streamsize)data.size());
  std::printf("wrote %s (%zu bytes)\n", path, data.size());
}

std::vector<uint8_t> targetSkip(uint32_t fn, std::vector<ModOp> mods,
                                uint32_t deblockIdc = 1, uint32_t firstMb = 0) {
  PSliceSpec t;
  t.firstMb = firstMb;
  t.frameNum = fn;
  t.modFlag = !mods.empty();
  t.mods = std::move(mods);
  t.deblockIdc = deblockIdc;
  return buildSkipOnlyPSlice(t, 1);
}
}  // namespace

int main() {
  const char* dir = "/Users/lzy/pro/UserFB/workspace/X3027/attempts/20261202T173057961906Z/repo/.task-build/dump";
  mkdir(dir, 0755);

  // 1) idc0 oldest: trio colors 16/72/200 + target fn3 mod {0,2} -> fn0=16
  {
    std::vector<uint8_t> s = buildTrioPrefix16(16, 72, 200, 2);
    appendPSlice(s, PSliceSpec{}, targetSkip(3, {{0, 2}}));
    // appendPSlice takes a spec for refIdc/type; default refIdc=0/type non-idr OK,
    // but it uses the passed rbsp only; rebuild via direct append to be safe:
    writeFile((std::string(dir) + "/01_idc0_oldest.264").c_str(), s);
  }
  // 2) two slices different lists (32x16): slice0 -> fn1=110, slice1 -> fn2=200
  {
    std::vector<uint8_t> s = buildTrioPrefix32x16(30, 110, 200, 2);
    PSliceSpec s0; s0.firstMb = 0; s0.frameNum = 3; s0.modFlag = true;
    s0.mods = {{0, 1}}; s0.deblockIdc = 1;
    appendPSlice(s, s0, buildSkipOnlyPSlice(s0, 1));
    PSliceSpec s1; s1.firstMb = 1; s1.frameNum = 3; s1.modFlag = true;
    s1.mods = {{0, 0}}; s1.deblockIdc = 1;
    appendPSlice(s, s1, buildSkipOnlyPSlice(s1, 1));
    writeFile((std::string(dir) + "/02_two_slices.264").c_str(), s);
  }
  // 3) cross-slice filter idc=0 (colors 200/100/110)
  writeFile((std::string(dir) + "/03_cross_filter_on.264").c_str(),
            buildCrossSliceFilterStream(0));
  // 4) cross-slice filter idc=1 (disabled)
  writeFile((std::string(dir) + "/04_cross_filter_off.264").c_str(),
            buildCrossSliceFilterStream(1));
  // 5) wrap across: prefix fn0..15 + target fn0 mod {0,2} -> fn13=216
  {
    std::vector<uint8_t> s = buildWrapPrefix(15);
    appendPSlice(s, PSliceSpec{}, targetSkip(0, {{0, 2}}));
    writeFile((std::string(dir) + "/05_wrap_across.264").c_str(), s);
  }
  // 6) default list: trio 16/72/200 + plain target fn3 -> newest 200
  {
    std::vector<uint8_t> s = buildTrioPrefix16(16, 72, 200, 2);
    appendPSlice(s, PSliceSpec{}, targetSkip(3, {}));
    writeFile((std::string(dir) + "/06_default.264").c_str(), s);
  }
  // 7) multi-op sequence (32x16): op0 {0,1}->fn1=110 at pos0; op1 {0,0}
  //    advances pred 1->0 -> fn0=16 moved to pos1; MB0 ref0=110, MB1 ref1=16.
  {
    std::vector<uint8_t> s = buildTrioPrefix32x16(16, 110, 200, 2);
    BitWriter w;
    PSliceSpec h;
    h.firstMb = 0; h.frameNum = 3; h.modFlag = true;
    h.mods = {{0, 1}, {0, 0}}; h.deblockIdc = 1;
    writePSliceHeader(w, h);
    w.putUE(0);  // mb_skip_run
    w.putUE(0);  // mb_type P_L0_16x16
    w.putUE(0);  // ref_idx 0
    w.putSE(0); w.putSE(0);
    w.putUE(0);  // cbp
    w.putUE(0);  // mb_skip_run
    w.putUE(0);  // mb_type
    w.putUE(1);  // ref_idx 1 -> reordered list[1] = fn0=16
    w.putSE(0); w.putSE(0);
    w.putUE(0);  // cbp
    w.putTrailingBits();
    appendPSlice(s, h, w.out);
    writeFile((std::string(dir) + "/07_multi_op.264").c_str(), s);
  }
  // 8) explicit refidx after single reorder (32x16): mod {0,2} -> list
  //    [fn0=16, fn2=200, fn1=72]; MB0 skip ->16; MB1 ref_idx=1 -> 200.
  {
    std::vector<uint8_t> s = buildTrioPrefix32x16(16, 72, 200, 2);
    BitWriter w;
    PSliceSpec h;
    h.firstMb = 0; h.frameNum = 3; h.modFlag = true;
    h.mods = {{0, 2}}; h.deblockIdc = 1;
    writePSliceHeader(w, h);
    w.putUE(1);  // mb_skip_run=1 -> MB0 P_Skip
    w.putUE(0);  // MB1 mb_type P_L0_16x16
    w.putUE(1);  // ref_idx 1 -> reordered [1] = fn2=200
    w.putSE(0); w.putSE(0);
    w.putUE(0);  // cbp
    w.putTrailingBits();
    appendPSlice(s, h, w.out);
    writeFile((std::string(dir) + "/08_explicit_refidx.264").c_str(), s);
  }
  return 0;
}
