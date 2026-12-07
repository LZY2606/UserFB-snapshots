// Package modulegraph hosts versioned application module graphs.
//
// A Manager builds a graph of Starlark modules from a source table and one
// or more roots, initializes the modules reachable from those roots, and
// publishes each completed graph as an immutable Snapshot. Requests that
// hold an older Snapshot keep calling the functions from that generation,
// while new requests observe the most recently published Snapshot.
//
// Reload applies source changes relative to an expected base version. When
// a module's source changes, that module and every module that depended on
// it in the previous graph are initialized again; unchanged modules keep
// their previously frozen exports by identity. A candidate graph is built
// completely before publication, so a parse, initialization, or missing-
// dependency failure publishes nothing. A failed candidate leaves no cached
// exports behind: a later retry initializes the unpublished modules again.
//
// Building never holds a lock over Current. Concurrent Reloads against the
// same base are not merged: the first successful publication wins and the
// other reports ErrStale.
package modulegraph
