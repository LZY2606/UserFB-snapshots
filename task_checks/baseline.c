#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "miniz.h"
int main(void) {
  mz_zip_archive writer = {0}, reader = {0};
  const char data[] = "fixture";
  void *buf = NULL;
  size_t size = 0;
  assert(mz_zip_writer_init_heap(&writer,0,0));
  assert(mz_zip_writer_add_mem(&writer,"report.txt",data,sizeof data,MZ_NO_COMPRESSION));
  assert(mz_zip_writer_finalize_heap_archive(&writer,&buf,&size));
  assert(mz_zip_writer_end(&writer));
  assert(mz_zip_reader_init_mem(&reader,buf,size,0));
  assert(mz_zip_validate_archive(&reader,0));
  mz_zip_archive_file_stat stat;
  assert(mz_zip_reader_file_stat(&reader,0,&stat));
  assert(strcmp(stat.m_filename,"report.txt") == 0 && stat.m_uncomp_size == sizeof data);
  assert(mz_zip_reader_end(&reader));
  mz_free(buf);
  puts("miniz wrote, opened and verified a synthetic ZIP");
}
