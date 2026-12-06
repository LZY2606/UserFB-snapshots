/*
 * picture_parallel_demo.cc
 *
 * Small command-line demo for the libde265 picture-parallelism switch:
 *
 *   picture_parallel_demo <input.h265> [worker-threads]
 *
 * It decodes the same Annex-B stream twice in separate decoder contexts:
 *   - once with de265_set_picture_parallelism(..., 1) (original path),
 *   - once with de265_set_picture_parallelism(..., 2) (two-picture overlap).
 *
 * The stream is split into NAL units and each NAL is pushed with its NAL
 * index as PTS, so every output frame carries a deterministic, sequence-wide
 * PTS.  For every output picture (in DPB output order) the demo records PTS,
 * POC and a FNV-1a summary of all three planes.  The two runs must produce
 * exactly the same ordered records; otherwise the demo returns non-zero.
 *
 * The demo only uses the public C API plus the read-only image/slice
 * accessors that ship with libde265.  Build with the same flags as
 * task_support/run.sh (see that script for the exact command).
 */

#include "libde265/de265.h"
#include "libde265/image.h"
#include "libde265/slice.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

constexpr uint64_t FNV_OFFSET = 14695981039346656037ULL;
constexpr uint64_t FNV_PRIME  = 1099511628211ULL;

using Bytes = std::vector<unsigned char>;

uint64_t fnv_plane(uint64_t h, const unsigned char* p, int stride, int w, int hgt)
{
    for (int y = 0; y < hgt; ++y) {
        const unsigned char* row = p + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            h ^= row[x];
            h *= FNV_PRIME;
        }
    }
    return h;
}

struct FrameRecord {
    int64_t pts;
    int poc;
    uint64_t pixel_hash;
};

struct RunResult {
    int frames = 0;
    int b_frames = 0;
    uint64_t global_hash = FNV_OFFSET;
    std::vector<FrameRecord> records;
};

struct StartCode { size_t begin; int len; };

// Split an Annex-B bytestream into NAL payloads (start codes excluded).
std::vector<std::vector<unsigned char>> split_nals(const Bytes& d)
{
    std::vector<StartCode> codes;
    for (size_t i = 0; i + 3 < d.size(); ) {
        if (i + 3 < d.size() && d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 0 &&
            i + 3 < d.size() && d[i + 3] == 1) {
            codes.push_back({i, 4});
            i += 4;
        }
        else if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            codes.push_back({i, 3});
            i += 3;
        }
        else {
            ++i;
        }
    }

    std::vector<std::vector<unsigned char>> nals;
    for (size_t k = 0; k < codes.size(); ++k) {
        size_t begin = codes[k].begin + codes[k].len;
        size_t end = (k + 1 < codes.size()) ? codes[k + 1].begin : d.size();
        if (end > begin) {
            nals.emplace_back(d.begin() + begin, d.begin() + end);
        }
    }
    return nals;
}

bool run_once(int picture_parallelism, int workers,
              const std::vector<std::vector<unsigned char>>& nals,
              RunResult& out)
{
    de265_decoder_context* dec = de265_new_decoder();
    if (!dec) {
        std::fprintf(stderr, "de265_new_decoder failed\n");
        return false;
    }

    de265_error err = de265_set_picture_parallelism(dec, picture_parallelism);
    if (err != DE265_OK) {
        std::fprintf(stderr, "de265_set_picture_parallelism(%d) failed: %s\n",
                     picture_parallelism, de265_get_error_text(err));
        de265_free_decoder(dec);
        return false;
    }

    if (workers > 0) {
        err = de265_start_worker_threads(dec, workers);
        if (!de265_isOK(err)) {
            std::fprintf(stderr, "de265_start_worker_threads(%d) failed: %s\n",
                         workers, de265_get_error_text(err));
            de265_free_decoder(dec);
            return false;
        }
    }

    // One push_NAL per NAL; PTS is the NAL ordinal.  Each picture inherits
    // the PTS of its first slice NAL, which is deterministic across runs.
    for (size_t i = 0; i < nals.size(); ++i) {
        err = de265_push_NAL(dec, nals[i].data(), static_cast<int>(nals[i].size()),
                             static_cast<de265_PTS>(i), nullptr);
        if (err != DE265_OK) {
            std::fprintf(stderr, "de265_push_NAL %zu failed: %s\n", i,
                         de265_get_error_text(err));
            de265_free_decoder(dec);
            return false;
        }
    }
    de265_flush_data(dec);

    int more = 1;
    int iterations = 0;
    while (more && iterations++ < 1000000) {
        int m = 0;
        err = de265_decode(dec, &m);
        more = m;

        if (err != DE265_OK &&
            err != DE265_ERROR_WAITING_FOR_INPUT_DATA &&
            err != DE265_ERROR_IMAGE_BUFFER_FULL) {
            std::fprintf(stderr, "de265_decode failed: %s\n",
                         de265_get_error_text(err));
            de265_free_decoder(dec);
            return false;
        }

        const de265_image* img;
        while ((img = de265_get_next_picture(dec)) != nullptr) {
            uint64_t frame_hash = FNV_OFFSET;
            bool is_b = false;

            for (const slice_segment_header* sh : img->slices) {
                is_b |= (sh->slice_type == SLICE_TYPE_B);
            }

            for (int c = 0; c < 3; ++c) {
                int stride = 0;
                int w = de265_get_image_width(img, c);
                int h = de265_get_image_height(img, c);
                const uint8_t* plane = de265_get_image_plane(img, c, &stride);
                if (plane && w > 0 && h > 0) {
                    frame_hash = fnv_plane(frame_hash, plane, stride, w, h);

                    // Sequence-wide summary in baseline order.
                    for (int y = 0; y < h; ++y) {
                        const unsigned char* row = plane + static_cast<size_t>(y) * stride;
                        for (int x = 0; x < w; ++x) {
                            out.global_hash ^= row[x];
                            out.global_hash *= FNV_PRIME;
                        }
                    }
                }
            }

            out.records.push_back({de265_get_image_PTS(img),
                                   img->PicOrderCntVal,
                                   frame_hash});
            ++out.frames;
            out.b_frames += is_b ? 1 : 0;
        }

        if (err == DE265_ERROR_WAITING_FOR_INPUT_DATA) break;
    }

    de265_error free_err = de265_free_decoder(dec);
    if (free_err != DE265_OK) {
        std::fprintf(stderr, "de265_free_decoder failed: %s\n",
                     de265_get_error_text(free_err));
        return false;
    }
    return true;
}

bool same_records(const RunResult& a, const RunResult& b)
{
    if (a.frames != b.frames || a.records.size() != b.records.size()) return false;
    if (a.global_hash != b.global_hash) return false;
    for (size_t i = 0; i < a.records.size(); ++i) {
        if (a.records[i].pts != b.records[i].pts ||
            a.records[i].poc != b.records[i].poc ||
            a.records[i].pixel_hash != b.records[i].pixel_hash) {
            std::fprintf(stderr,
                         "record mismatch at %zu: mode1(pts=%lld poc=%d hash=%016llx) "
                         "mode2(pts=%lld poc=%d hash=%016llx)\n",
                         i,
                         (long long)a.records[i].pts, a.records[i].poc,
                         (unsigned long long)a.records[i].pixel_hash,
                         (long long)b.records[i].pts, b.records[i].poc,
                         (unsigned long long)b.records[i].pixel_hash);
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <input.h265> [worker-threads]\n", argv[0]);
        return 2;
    }

    int workers = (argc >= 3) ? std::atoi(argv[2]) : 4;
    if (workers < 0) workers = 0;

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "cannot open input file: %s\n", argv[1]);
        return 2;
    }
    Bytes bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        std::fprintf(stderr, "input file is empty: %s\n", argv[1]);
        return 2;
    }

    std::vector<std::vector<unsigned char>> nals = split_nals(bytes);
    std::printf("picture_parallel_demo: %s (%zu bytes, %zu NALs, %d workers)\n",
                argv[1], bytes.size(), nals.size(), workers);

    RunResult sequential;
    RunResult parallel;

    if (!run_once(1, workers, nals, sequential)) return 1;
    std::printf("PICTURE_PARALLEL_DEMO mode=1 frames=%d b=%d pts_first=%lld "
                "pixel_fnv=%016llx\n",
                sequential.frames, sequential.b_frames,
                sequential.records.empty() ? 0 : (long long)sequential.records.front().pts,
                (unsigned long long)sequential.global_hash);

    if (!run_once(2, workers, nals, parallel)) return 1;
    std::printf("PICTURE_PARALLEL_DEMO mode=2 frames=%d b=%d pts_first=%lld "
                "pixel_fnv=%016llx\n",
                parallel.frames, parallel.b_frames,
                parallel.records.empty() ? 0 : (long long)parallel.records.front().pts,
                (unsigned long long)parallel.global_hash);

    if (sequential.frames <= 0) {
        std::fprintf(stderr, "no frames decoded\n");
        return 1;
    }

    if (!same_records(sequential, parallel)) {
        std::fprintf(stderr, "PICTURE_PARALLEL_DEMO MISMATCH: mode 1 and 2 differ\n");
        return 1;
    }

    std::printf("PICTURE_PARALLEL_DEMO_COMPLETE frames=%d pts_and_pixels_identical=1\n",
                sequential.frames);
    return 0;
}
