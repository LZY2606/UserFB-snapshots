#include <assert.h>
#include <stdio.h>
#include "pb_decode.h"
#include "pb_encode.h"
int main(void) {
  pb_byte_t bytes[8];
  pb_ostream_t output = pb_ostream_from_buffer(bytes,sizeof bytes);
  const pb_byte_t word[] = {'o','k'};
  assert(pb_encode_string(&output,word,sizeof word));
  pb_istream_t input = pb_istream_from_buffer(bytes,output.bytes_written), inner;
  assert(pb_make_string_substream(&input,&inner));
  pb_byte_t actual[2];
  assert(pb_read(&inner,actual,sizeof actual));
  assert(pb_close_string_substream(&input,&inner));
  assert(input.bytes_left == 0 && actual[0]=='o' && actual[1]=='k');
  puts("nanopb bounded one generated string substream");
}
