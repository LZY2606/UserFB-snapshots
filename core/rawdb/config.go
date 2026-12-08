// Copyright 2024 The go-ethereum Authors
// This file is part of the go-ethereum library.
//
// The go-ethereum library is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.

package rawdb

import "errors"

// freezerTableConfig contains the settings for a freezer table.
type freezerTableConfig struct {
	// noSnappy disables item compression when true.
	noSnappy bool

	// tailGroup names a logical group of tables that share the same tail
	// position.
	tailGroup string
}

// errOutOrderInsertion is returned if the user attempts to inject out-of-order
// binary blobs into the freezer.
var errOutOrderInsertion = errors.New("the append operation is out-order")

// freezerTableSize defines the maximum size of freezer data files.
const freezerTableSize = 2 * 1000 * 1000 * 1000
