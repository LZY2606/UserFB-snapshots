#include "ymfm_opm.h"
#include <cstdio>
int main() {
    ymfm::ymfm_interface bus;
    ymfm::ym2151 chip(bus);
    chip.reset();
    if (chip.sample_rate(3579545) != 55930) return 1;
    auto write = [&](unsigned a,unsigned data) { chip.write_address(a); chip.write_data(data); };
    write(0x20, 0xc7); write(0x28, 0x4a);
    for (unsigned i=0;i<4;++i) {
        write(0x40+i*8,1); write(0x60+i*8,0); write(0x80+i*8,31);
    }
    write(0x08,0x78);
    ymfm::ym2151::output_data out[1024];
    chip.generate(out,1024);
    int active=0;
    for (const auto &frame : out) {
        if (frame.data[0]!=frame.data[1]) return 2;
        active += (frame.data[0] != 0);
    }
    if (active < 100) return 3;
    std::puts("BASELINE_OK");
}
