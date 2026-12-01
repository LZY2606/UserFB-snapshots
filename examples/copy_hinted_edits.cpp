/*
 * copy_hinted_edits.cpp - command line example for MP4CopyHintedTrack.
 *
 * Usage:
 *   copy_hinted_edits INPUT.mp4 OUTPUT.mp4
 *
 * Reads INPUT.mp4 (an ordinary self-contained avc1/mp4v file with one
 * RTP hint track whose media track carries an edit list), creates
 * OUTPUT.mp4 and writes a new independent media/hint track pair with
 * edit-occurrence aware sample reference remapping.
 *
 * Build (as driven by task_support/run.sh):
 *   c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -Iinclude \
 *       examples/copy_hinted_edits.cpp .task-build/lib/libmp4v2.a \
 *       -o .task-build/example
 */

#include <mp4v2/mp4v2.h>

#include <cstdio>
#include <cstring>

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: %s INPUT.mp4 OUTPUT.mp4\n",
                     argc > 0 ? argv[0] : "copy_hinted_edits");
        return 2;
    }

    const char* inputPath  = argv[1];
    const char* outputPath = argv[2];

    MP4FileHandle src = MP4Read(inputPath);
    if (src == MP4_INVALID_FILE_HANDLE) {
        std::fprintf(stderr, "copy_hinted_edits: cannot read %s\n",
                     inputPath);
        return 1;
    }

    MP4TrackId srcHint =
        MP4FindTrackId(src, 0, MP4_HINT_TRACK_TYPE);
    if (srcHint == MP4_INVALID_TRACK_ID) {
        std::fprintf(stderr,
                     "copy_hinted_edits: no RTP hint track in %s\n",
                     inputPath);
        MP4Close(src);
        return 1;
    }

    // Remove a pre-existing output so MP4Create starts from a clean file.
    std::remove(outputPath);

    MP4FileHandle dst = MP4Create(outputPath);
    if (dst == MP4_INVALID_FILE_HANDLE) {
        std::fprintf(stderr, "copy_hinted_edits: cannot create %s\n",
                     outputPath);
        MP4Close(src);
        return 1;
    }

    MP4TrackId mediaOut = MP4_INVALID_TRACK_ID;
    MP4TrackId hintOut  = MP4_INVALID_TRACK_ID;
    bool ok = MP4CopyHintedTrack(src, srcHint, dst, &mediaOut, &hintOut);

    MP4Close(dst);
    MP4Close(src);

    if (!ok || mediaOut == MP4_INVALID_TRACK_ID ||
        hintOut == MP4_INVALID_TRACK_ID) {
        std::fprintf(stderr,
                     "copy_hinted_edits: MP4CopyHintedTrack failed for %s\n",
                     inputPath);
        return 1;
    }

    std::printf("COPY_HINTED_EDITS_OK input=%s output=%s media_track=%u "
                "hint_track=%u\n",
                inputPath, outputPath, mediaOut, hintOut);
    return 0;
}
