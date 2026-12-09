/* Copyright 2013 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

/* A very simple commandline tool for decompressing woff2 format files to true
   type font files. */

#include <cstdio>
#include <cstdlib>
#include <string>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "./file.h"
#include <woff2/decode.h>

namespace {

// WOFF2Out that writes directly to a file, so peak memory stays small and
// independent of the (untrustworthy) declared output size.
class WOFF2FileOut : public woff2::WOFF2Out {
 public:
  explicit WOFF2FileOut(std::FILE* file) : file_(file), offset_(0) {}

  bool Write(const void* buf, size_t n) override {
    return Write(buf, offset_, n);
  }
  bool Write(const void* buf, size_t offset, size_t n) override {
    if (n > 0) {
#if defined(_WIN32)
      if (_fseeki64(file_, static_cast<__int64>(offset), SEEK_SET) != 0) {
#else
      if (std::fseek(file_, static_cast<long>(offset), SEEK_SET) != 0) {
#endif
        return false;
      }
      if (std::fwrite(buf, 1, n, file_) != n) {
        return false;
      }
    }
    if (offset + n > offset_) {
      offset_ = offset + n;
    }
    return true;
  }
  size_t Size() override { return offset_; }

 private:
  std::FILE* file_;
  size_t offset_;
};

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "One argument, the input filename, must be provided.\n");
    return 1;
  }

  std::string filename(argv[1]);
  std::string outfilename = filename.substr(0, filename.find_last_of(".")) + ".ttf";

  std::string input = woff2::GetFileContent(filename);
  const uint8_t* raw_input = reinterpret_cast<const uint8_t*>(input.data());

  // Decode into a temporary file and move it into place only on success, so
  // a failed conversion never leaves a partial or truncated output behind.
#if defined(_WIN32)
  const int pid = _getpid();
#else
  const int pid = getpid();
#endif
  std::string tmpfilename =
      outfilename + ".tmp." + std::to_string(static_cast<long long>(pid));
  std::FILE* tmpfile = std::fopen(tmpfilename.c_str(), "wb");
  if (tmpfile == nullptr) {
    fprintf(stderr, "Could not open %s for writing.\n", tmpfilename.c_str());
    return 1;
  }

  bool ok;
  {
    WOFF2FileOut out(tmpfile);
    ok = woff2::ConvertWOFF2ToTTF(raw_input, input.size(), &out);
  }
  if (std::fclose(tmpfile) != 0) {
    ok = false;
  }

  if (ok) {
    ok = std::rename(tmpfilename.c_str(), outfilename.c_str()) == 0;
  }
  if (!ok) {
    std::remove(tmpfilename.c_str());
  }
  return ok ? 0 : 1;
}
