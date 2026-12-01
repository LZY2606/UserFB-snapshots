#include <cstdint>
#include <cstdio>
int main() {
 const std::uint32_t n=65537;
 const std::uint16_t cap=static_cast<std::uint16_t>(n);
 if(cap!=1 || static_cast<std::size_t>(n)<=cap) return 1;
 for(std::uint32_t x=65537;x<=65539;++x)
  if(static_cast<std::size_t>(static_cast<std::uint16_t>(x))+65536!=x) return 2;
 std::puts("NATIVE_NARROWING_WITNESS_OK");
}
