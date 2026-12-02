#include <cstdint>
#include "StdAllocator.h"
#include "decoder/h264_decoder.h"
int main(){ tinyh264::AllocatorMemoryResource<tinyh264::StdAllocator<uint8_t>> mr; tinyh264::SoftwareDecoder d(mr); (void)d; return 0; }
