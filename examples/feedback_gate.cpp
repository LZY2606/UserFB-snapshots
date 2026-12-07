/*
 * SRT - Secure, Reliable, Transport
 * Copyright (c) 2024 Haivision Systems Inc.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 */

// Example for the optional feedback silence protection
// (srt_set_feedback_gate). It only exercises the public configuration API:
// valid live/message configuration, disabling, and the rejection rules for
// bad parameters. It opens no connection and sends no data.

#include <cstdio>
#include <cstdlib>

#include "srt.h"

namespace {

int expect_ok(SRTSOCKET u, int quiet_ms, int probe_ms, const char* label)
{
    const int rc = srt_set_feedback_gate(u, quiet_ms, probe_ms);
    if (rc != 0)
    {
        std::fprintf(stderr, "%s: expected success for (%d, %d), got SRT_ERROR\n",
                     label, quiet_ms, probe_ms);
        return 1;
    }
    return 0;
}

int expect_error(SRTSOCKET u, int quiet_ms, int probe_ms, const char* label)
{
    const int rc = srt_set_feedback_gate(u, quiet_ms, probe_ms);
    if (rc != SRT_ERROR)
    {
        std::fprintf(stderr, "%s: expected SRT_ERROR for (%d, %d), got %d\n",
                     label, quiet_ms, probe_ms, rc);
        return 1;
    }
    return 0;
}

} // namespace

int main()
{
    if (srt_startup() != 0)
    {
        std::fprintf(stderr, "srt_startup failed\n");
        return 1;
    }

    int failures = 0;

    // A freshly created socket is a regular live/message socket and accepts
    // the protection both before connecting and (in a real deployment) after.
    const SRTSOCKET u = srt_create_socket();
    if (u == SRT_INVALID_SOCK)
    {
        std::fprintf(stderr, "srt_create_socket failed\n");
        srt_cleanup();
        return 1;
    }

    // Valid configuration at the boundary of the accepted ranges.
    failures += expect_ok(u, 100, 20, "enable");
    failures += expect_ok(u, 50, 1, "minimum-range");
    failures += expect_ok(u, 60000, 60000, "maximum-range");

    // Disabling must always succeed and leaves normal sending intact.
    failures += expect_ok(u, 0, 0, "disable");

    // Invalid parameter combinations are rejected and leave state untouched.
    failures += expect_error(u, 49, 1, "quiet-too-small");
    failures += expect_error(u, 60001, 1, "quiet-too-large");
    failures += expect_error(u, 100, 101, "probe-larger-than-quiet");
    failures += expect_error(u, 0, 20, "mixed-zero");
    failures += expect_error(u, 100, 0, "mixed-zero-2");
    failures += expect_error(u, -100, -20, "negative");

    // An unknown socket id is rejected.
    failures += expect_error(SRT_INVALID_SOCK, 100, 20, "bad-socket");

    // A file/stream (non-message) socket is out of scope. Switch to file mode
    // and confirm the call is rejected.
    const SRT_TRANSTYPE filemode = SRTT_FILE;
    if (srt_setsockopt(u, 0, SRTO_TRANSTYPE, &filemode, sizeof(filemode)) != 0)
    {
        std::fprintf(stderr, "SRTO_TRANSTYPE file setup failed\n");
        ++failures;
    }
    else
    {
        failures += expect_error(u, 100, 20, "file-mode-rejected");
    }

    srt_close(u);
    srt_cleanup();

    if (failures == 0)
        std::printf("feedback_gate example: all configuration checks passed\n");
    else
        std::printf("feedback_gate example: %d check(s) failed\n", failures);

    return failures == 0 ? 0 : 1;
}
