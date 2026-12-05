package com.quantlab.quantity;

import java.util.concurrent.ConcurrentHashMap;
import java.util.Map;

/**
 * Tracks the newest request version seen per session so that validation results carrying an
 * old version can be flagged. The client-side gate is the authoritative protection against an
 * out-of-order response overwriting a newer value; this server-side marker makes stale
 * requests observable in the API and CLI.
 */
public final class VersionGuard {

    private final Map<String, Long> newestVersionBySession = new ConcurrentHashMap<>();

    /**
     * Observe {@code version} for {@code session}.
     *
     * @return {@code true} when this version is strictly older than a previously observed one
     *         (a retry of the same version is not stale).
     */
    public boolean isStale(String session, long version) {
        if (session == null || session.isEmpty()) {
            return false;
        }
        Long previous = newestVersionBySession.get(session);
        if (previous == null || version > previous) {
            newestVersionBySession.put(session, version);
            return false;
        }
        return version < previous;
    }
}
