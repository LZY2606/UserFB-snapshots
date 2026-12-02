#include "x64.hpp"
#include "toolbox.hpp"
#include "options.hpp"
#include <fstream>
#include <cstdlib>
#include <iostream>
#define REQUIRE(x) do { if (!(x)) { std::cerr << "baseline failure: " #x << '\n'; return 1; } } while (0)
int main() {
  std::vector<uint8_t> code={0x5f,0xc3,0x90,0x5f,0xc3};
  x64 cpu; std::mutex m; GadgetMultiset all;
  g_opts.print_bytes=true;
  cpu.find_gadget_in_memory(code,0x1111111141414100ULL,2,all,0,m);
  REQUIRE(all.size()==5);
  unsigned pops=0; for(const auto &g:all) { REQUIRE(g.get_size()>0); if(g.get_disassembly().find("pop rdi")!=std::string::npos)++pops; }
  REQUIRE(pops==3);
  uint64_t filtered=0; auto unique=only_unique_gadgets(all,{},filtered);
  REQUIRE(unique.size()==3 && filtered==0);
  unsigned occurrences=0; for(const auto &g:unique) occurrences+=g.get_nb();
  REQUIRE(occurrences==5);
  REQUIRE(!does_badbytes_filter_apply(0x1111111141414141ULL,{0x11}));
  std::ofstream raw(".task-build/sample.bin",std::ios::binary);raw.write((const char*)code.data(),code.size());raw.close(); REQUIRE(raw.good());
  std::cout << "RP_BASELINE_OK gadgets=5 unique=3 occurrences=5 bytes=5 legacy_high_byte_filter=0\n";
}
