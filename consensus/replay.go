package consensus

import (
	"errors"
	"fmt"
	"hash/crc32"
	"io"
)

var crc32c = crc32.MakeTable(crc32.Castagnoli)

// ErrWALHasEndHeight is returned by CatchupReplay when the WAL already holds
// the #ENDHEIGHT marker of the height that is about to be replayed.
var ErrWALHasEndHeight = errors.New("wal should not contain #ENDHEIGHT")

// CatchupReplay replays the messages written to the WAL since the last
// committed block, i.e. everything after #ENDHEIGHT for csHeight-1 (or the
// genesis marker #ENDHEIGHT 0 when csHeight is the initial height).
//
// This is the WAL half of (*State).catchupReplay; handle receives every
// message in the order it was written. It is exported so the replay can be
// driven without a full consensus state (see cmd/walcrash).
func CatchupReplay(wal WAL, csHeight, initialHeight int64, handle func(*TimedWALMessage) error) error {
	// Ensure that #ENDHEIGHT for this height doesn't exist.
	// NOTE: This is just a sanity check. As far as we know things work fine
	// without it, and Handshake could reuse State if it weren't for
	// this check (since we can crash after writing #ENDHEIGHT).
	//
	// Ignore data corruption errors since this is a sanity check.
	gr, found, err := wal.SearchForEndHeight(csHeight, &WALSearchOptions{IgnoreDataCorruptionErrors: true})
	if err != nil {
		return err
	}
	if gr != nil {
		if err := gr.Close(); err != nil {
			return err
		}
	}
	if found {
		return fmt.Errorf("%w %d", ErrWALHasEndHeight, csHeight)
	}

	// Search for last height marker.
	//
	// Ignore data corruption errors in previous heights because we only care about last height
	if csHeight < initialHeight {
		return fmt.Errorf("cannot replay height %v, below initial height %v", csHeight, initialHeight)
	}
	endHeight := csHeight - 1
	if csHeight == initialHeight {
		endHeight = 0
	}
	gr, found, err = wal.SearchForEndHeight(endHeight, &WALSearchOptions{IgnoreDataCorruptionErrors: true})
	if err != nil && err != io.EOF {
		return err
	}
	if !found {
		return fmt.Errorf("cannot replay height %d. WAL does not contain #ENDHEIGHT for %d", csHeight, endHeight)
	}
	defer gr.Close()

	dec := NewWALDecoder(gr)
	for {
		msg, err := dec.Decode()
		switch {
		case err == io.EOF:
			return nil
		case IsDataCorruptionError(err):
			return err
		case err != nil:
			return err
		}
		if err := handle(msg); err != nil {
			return err
		}
	}
}
