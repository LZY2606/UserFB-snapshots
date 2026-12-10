/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* A very simple commandline tool for decompressing woff2 format files to true
   type font files. */

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "./file.h"
#include <woff2/decode.h>
#include <woff2/output.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

#if !defined(_WIN32)
// Streams decoder output to a file instead of building it in memory, so
// peak heap usage does not scale with the (untrusted) output size.
// Enforces the same kDefaultMaxSize limit as WOFF2StringOut.
class WOFF2FileOut : public woff2::WOFF2Out {
 public:
  explicit WOFF2FileOut(FILE* file) : file_(file), offset_(0) {}

  bool Write(const void* buf, size_t n) override {
    return Write(buf, offset_, n);
  }

  bool Write(const void* buf, size_t offset, size_t n) override {
    if (offset > woff2::kDefaultMaxSize || n > woff2::kDefaultMaxSize - offset) {
      return false;
    }
    if (n > 0) {
      if (fseeko(file_, static_cast<off_t>(offset), SEEK_SET) != 0) {
        return false;
      }
      if (fwrite(buf, 1, n, file_) != n) {
        return false;
      }
    }
    offset_ = std::max(offset_, offset + n);
    return true;
  }

  size_t Size() override { return offset_; }

 private:
  FILE* file_;
  size_t offset_;
};
#endif

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "One argument, the input filename, must be provided.\n");
    return 1;
  }

  std::string filename(argv[1]);
  std::string outfilename = filename.substr(0, filename.find_last_of(".")) + ".ttf";

  // Note: update woff2_dec_fuzzer_new_entry.cc if this pattern changes.
  std::string input = woff2::GetFileContent(filename);
  const uint8_t* raw_input = reinterpret_cast<const uint8_t*>(input.data());

#if !defined(_WIN32)
  // Decode into a temporary file and move it into place only on success, so
  // a failed conversion never leaves a partial (or clobbered) .ttf behind.
  std::vector<char> tmpfilename(outfilename.begin(), outfilename.end());
  const char suffix[] = ".tmp.XXXXXX";
  tmpfilename.insert(tmpfilename.end(), suffix, suffix + sizeof(suffix));
  int tmp_fd = mkstemp(&tmpfilename[0]);
  if (tmp_fd == -1) {
    perror("mkstemp");
    return 1;
  }
  FILE* tmp_file = fdopen(tmp_fd, "wb+");
  if (tmp_file == NULL) {
    close(tmp_fd);
    unlink(&tmpfilename[0]);
    return 1;
  }

  bool ok = false;
  {
    WOFF2FileOut out(tmp_file);
    ok = woff2::ConvertWOFF2ToTTF(raw_input, input.size(), &out);
  }
  if (ok && fflush(tmp_file) != 0) {
    ok = false;
  }
  fclose(tmp_file);

  if (ok) {
    ok = rename(&tmpfilename[0], outfilename.c_str()) == 0;
  }
  if (!ok) {
    unlink(&tmpfilename[0]);
  }
  return ok ? 0 : 1;
#else
  std::string output(
      std::min(woff2::ComputeWOFF2FinalSize(raw_input, input.size()),
               woff2::kDefaultMaxSize),
      0);
  woff2::WOFF2StringOut out(&output);

  const bool ok = woff2::ConvertWOFF2ToTTF(raw_input, input.size(), &out);

  if (ok) {
    woff2::SetFileContents(outfilename, output.begin(),
        output.begin() + out.Size());
  }
  return ok ? 0 : 1;
#endif
}
