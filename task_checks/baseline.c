#include <assert.h>
#include <stdio.h>
#include "mpack/mpack.h"
int main(void) {
  char buf[64];
  mpack_writer_t writer;
  mpack_writer_init(&writer,buf,sizeof buf);
  mpack_start_array(&writer,2);
  mpack_write_i32(&writer,17);
  mpack_write_cstr(&writer,"sample");
  mpack_finish_array(&writer);
  size_t used=mpack_writer_buffer_used(&writer);
  assert(mpack_writer_destroy(&writer) == mpack_ok);
  mpack_tree_t tree;
  mpack_tree_init_data(&tree,buf,used);
  mpack_tree_parse(&tree);
  mpack_node_t n=mpack_tree_root(&tree);
  mpack_node_t t=mpack_node_array_at(n,0);
  assert(mpack_node_array_length(n)==2 && mpack_node_i32(t)==17);
  assert(mpack_tree_destroy(&tree) == mpack_ok);
  puts("mpack generated and read a finite synthetic message");
}
