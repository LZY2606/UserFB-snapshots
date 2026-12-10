// Copyright (c) 2018-2026 Burak Sezer
// All rights reserved.
//
// This code is licensed under the MIT License.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and / or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

// Package consistent provides a consistent hashing function with bounded loads. This implementation also adds
// partitioning logic on top of the original algorithm. For more information about the underlying algorithm,
// please take a look at https://research.googleblog.com/2017/04/consistent-hashing-with-bounded-loads.html
//
// Example Use:
//
//	cfg := consistent.Config{
//		PartitionCount:    71,
//		ReplicationFactor: 20,
//		Load:              1.25,
//		Hasher:            hasher{},
//	}
//
// Now you can create a new Consistent instance. This function can take a list of the members.
//
//	c := consistent.New(members, cfg)
//
// In the following sample, you add a new Member to the consistent hash ring. myMember is just a Go struct that
// implements the Member interface. You should know that modifying the consistent hash ring distributes partitions among
// members using the algorithm defined on Google Research Blog.
//
//	c.Add(myMember)
//
// Remove a member from the consistent hash ring:
//
//	c.Remove(member-name)
//
// LocateKey hashes the key and calculates partition ID with this modulo operation: MOD(hash result, partition count)
// The owner of the partition is already calculated by New/Add/Remove. LocateKey just returns the member that is responsible
// for the key.
//
//	key := []byte("my-key")
//	member := c.LocateKey(key)
package consistent

import (
	"encoding/binary"
	"errors"
	"fmt"
	"math"
	"sort"
	"sync"
)

const (
	DefaultPartitionCount    int     = 271
	DefaultReplicationFactor int     = 20
	DefaultLoad              float64 = 1.25
)

// ErrInsufficientMemberCount represents an error which means there are not enough members to complete the task.
var ErrInsufficientMemberCount = errors.New("insufficient member count")

// ErrPartitionNotFound represents an error which means the given partition id is out of range.
var ErrPartitionNotFound = errors.New("partition not found")

// Hasher is responsible for generating an unsigned, 64-bit hash of the provided byte slice.
// Hasher should minimize collisions (generating the same hash for different byte slice),
// and while performance is also important, fast functions are preferable (i.e.
// you can use FarmHash family).
type Hasher interface {
	Sum64([]byte) uint64
}

// Member interface represents a member in the consistent hash ring.
type Member interface {
	String() string
}

// Config represents a structure to control the consistent package.
type Config struct {
	// Hasher is responsible for generating an unsigned, 64-bit hash of the provided byte slice.
	Hasher Hasher

	// Keys are distributed among partitions. Prime numbers are good to
	// distribute keys uniformly. Select a big PartitionCount if you have
	// too many keys.
	PartitionCount int

	// Members are replicated on consistent hash ring. This number means that a member
	// how many times replicated on the ring.
	ReplicationFactor int

	// Load is used to calculate the average load. See the code, the paper and Google's blog post to learn about it.
	Load float64

	// ReplicaKey is a function that builds the ring key of a virtual node.
	ReplicaKey func(name string, idx int) []byte
}

// Consistent holds the information about the members of the consistent hash circle.
//
// The partition table is a function of the current member set alone, not of the
// order in which members joined or left. Add and Remove rebuild the table with
// the same bounded-load pass that New runs, so a ring that has seen churn ends
// up with the table New would build for the same members.
//
// The fields below the maps are scratch state for that pass. They are allocated
// once and reused, so a membership change does not build a new table in the
// heap.
type Consistent struct {
	mu sync.RWMutex

	config         Config
	hasher         Hasher
	sortedSet      []uint64
	partitionCount uint64
	members        map[string]Member
	ring           map[uint64]Member

	// sortedOwner runs parallel to sortedSet and holds the index of the member
	// that owns each ring position. Equal hashes are merged into one position;
	// the member with the greater name owns it, which keeps the ring a function
	// of the member set.
	sortedOwner []int32
	ringBufH    []uint64 // scratch space for ringInsert and ringRemove
	ringBufO    []int32

	// replicaHashes holds the ring hashes of every member, in member index
	// order. Remove reads them instead of hashing the replica keys again. The
	// index of a removed member is reused by the next Add, so the slice stays
	// as long as the largest member set the ring ever held.
	replicaHashes []uint64
	replicaSlots  int     // replicaHashes[i*replicaSlots+j] is replica j of member i
	freeIdx       []int32 // member indexes that a Remove freed

	// partHashes is the hash of every partition key, computed once in New.
	// partOrder sorts the partition ids by that hash, so the ring is walked
	// once per pass instead of once per partition. partStart is the ring
	// position a partition starts its search from, and partStartOwner the
	// member that owns that position.
	partHashes     []uint64
	partOrder      []int32
	partStart      []int32
	partStartOwner []int32
	partitions     []int32 // owner member index of every partition, -1 if none

	memberIdx     map[string]int32 // member name to index in memberByIndex
	memberByIndex []Member         // member index to member; nil after Remove
	memberNames   []string
	loadCounts    []int32 // partitions owned, per member index
	posHead       []int32 // per member index: first ring position it owns
	posNext       []int32 // per ring position: next position of the same member
	dsu           []int32 // successor with deletes over ring positions
}

// New creates and returns a new Consistent object.
func New(members []Member, config Config) *Consistent {
	if config.Hasher == nil {
		panic("Hasher cannot be nil")
	}
	if config.PartitionCount == 0 {
		config.PartitionCount = DefaultPartitionCount
	}
	if config.ReplicationFactor == 0 {
		config.ReplicationFactor = DefaultReplicationFactor
	}
	if config.Load == 0 {
		config.Load = DefaultLoad
	}
	if config.ReplicaKey == nil {
		config.ReplicaKey = DefaultReplicaKey
	}

	c := &Consistent{
		config:         config,
		members:        make(map[string]Member, len(members)),
		memberIdx:      make(map[string]int32, len(members)),
		ring:           make(map[uint64]Member, len(members)*config.ReplicationFactor),
		partitionCount: uint64(config.PartitionCount),
	}

	c.hasher = config.Hasher

	p := config.PartitionCount
	c.partitions = make([]int32, p)
	c.partHashes = make([]uint64, p)
	c.partOrder = make([]int32, p)
	c.partStart = make([]int32, p)
	c.partStartOwner = make([]int32, p)
	bs := make([]byte, 8)
	for partID := 0; partID < p; partID++ {
		binary.LittleEndian.PutUint64(bs, uint64(partID))
		c.partHashes[partID] = c.hasher.Sum64(bs)
		c.partOrder[partID] = int32(partID)
		c.partitions[partID] = -1
	}
	// Partitions are assigned in ascending id order, like the original
	// distribution loop. The sort only arranges their hashes so the ring is
	// walked once instead of once per partition. Equal hashes fall back to id
	// order to keep that assignment order.
	sort.Slice(c.partOrder, func(i, j int) bool {
		a, b := c.partOrder[i], c.partOrder[j]
		if c.partHashes[a] == c.partHashes[b] {
			return a < b
		}
		return c.partHashes[a] < c.partHashes[b]
	})

	ringLen := len(members) * config.ReplicationFactor
	c.sortedSet = make([]uint64, 0, ringLen)
	c.sortedOwner = make([]int32, 0, ringLen)
	c.ringBufH = make([]uint64, 0, ringLen)
	c.ringBufO = make([]int32, 0, ringLen)
	c.replicaSlots = config.ReplicationFactor
	c.replicaHashes = make([]uint64, 0, ringLen)
	c.memberByIndex = make([]Member, 0, len(members))
	c.memberNames = make([]string, 0, len(members))
	c.loadCounts = make([]int32, 0, len(members))
	c.posHead = make([]int32, 0, len(members))

	for _, member := range members {
		c.add(member)
	}
	c.rebuildPartitions()
	return c
}

// GetMembers returns a thread-safe copy of members. If there are no members, it returns an empty slice of Member.
func (c *Consistent) GetMembers() []Member {
	c.mu.RLock()
	defer c.mu.RUnlock()

	// Create a thread-safe copy of member list.
	members := make([]Member, 0, len(c.members))
	for _, member := range c.members {
		members = append(members, member)
	}
	return members
}

// AverageLoad exposes the current average load.
func (c *Consistent) AverageLoad() float64 {
	c.mu.RLock()
	defer c.mu.RUnlock()

	return c.averageLoad()
}

func (c *Consistent) averageLoad() float64 {
	if len(c.members) == 0 {
		return 0
	}

	avgLoad := float64(c.partitionCount) / float64(len(c.members)) * c.config.Load
	return math.Ceil(avgLoad)
}

// dsuFind returns the first ring position at or after x that can take a
// partition. n means that every position in that range belongs to a full
// member.
func (c *Consistent) dsuFind(x int32) int32 {
	for c.dsu[x] != x {
		c.dsu[x] = c.dsu[c.dsu[x]]
		x = c.dsu[x]
	}
	return x
}

// retire drops every ring position of a member that reached the average load.
// Those positions never become free again, so the partition search skips them
// with a successor structure instead of walking them.
func (c *Consistent) retire(mid int32) {
	for idx := c.posHead[mid]; idx >= 0; idx = c.posNext[idx] {
		c.dsu[idx] = idx + 1
	}
}

// rebuildPartitions distributes every partition over the current members with
// the bounded-load algorithm New uses. The table depends only on the member set
// and on their virtual nodes, so it does not matter in which order members
// joined or left.
func (c *Consistent) rebuildPartitions() {
	p := len(c.partitions)
	n := len(c.sortedSet)

	if len(c.members) == 0 || n == 0 {
		c.emptyPartitions()
		return
	}

	avgLoad := c.averageLoad()
	if avgLoad < 1 {
		// No member can take even one partition.
		panic("not enough room to distribute partitions")
	}
	limit := int32(avgLoad) // avgLoad is the ceiling, so it is a whole number

	// Reset the load counts.
	c.loadCounts = c.loadCounts[:len(c.memberByIndex)]
	for i := range c.loadCounts {
		c.loadCounts[i] = 0
	}

	// Link the ring positions of every member, so a full member can retire all
	// of its positions at once.
	if cap(c.posHead) < len(c.memberByIndex) {
		c.posHead = make([]int32, 2*len(c.memberByIndex))
	}
	c.posHead = c.posHead[:len(c.memberByIndex)]
	for i := range c.posHead {
		c.posHead[i] = -1
	}
	if cap(c.posNext) < n {
		c.posNext = make([]int32, 2*n)
	}
	c.posNext = c.posNext[:0]
	for i := 0; i < n; i++ {
		mid := c.sortedOwner[i]
		// Prepend this position to its member's list.
		c.posNext = append(c.posNext, c.posHead[mid])
		c.posHead[mid] = int32(i)
	}

	// Every position starts out free. n is the sentinel that means "no free
	// position left".
	if cap(c.dsu) < n+1 {
		c.dsu = make([]int32, 2*n+2)
	}
	c.dsu = c.dsu[:n+1]
	for i := 0; i <= n; i++ {
		c.dsu[i] = int32(i)
	}

	// Find the ring position every partition starts its search from: the first
	// position whose hash is greater than or equal to the partition's own, or
	// the first position when there is none. Both lists are sorted by hash, so
	// one merge finds them all.
	j := 0
	for i := 0; i < n && j < p; i++ {
		h := c.sortedSet[i]
		owner := c.sortedOwner[i]
		for j < p && c.partHashes[c.partOrder[j]] <= h {
			id := c.partOrder[j]
			c.partStart[id] = int32(i)
			c.partStartOwner[id] = owner
			j++
		}
	}
	for ; j < p; j++ {
		id := c.partOrder[j]
		c.partStart[id] = 0
		c.partStartOwner[id] = c.sortedOwner[0]
	}

	// Assign in ascending partition id order, like the original distribution
	// loop. Which partition is pushed to another member when a member fills up
	// depends on this order.
	//
	// While the member at a partition's starting position is below the limit,
	// the position is free: a position is retired only when its member reaches
	// the limit. Most partitions take this fast path.
	parts, starts, counts := c.partitions, c.partStartOwner, c.loadCounts
	for partID := 0; partID < p; partID++ {
		mid := starts[partID]
		if counts[mid] < limit {
			parts[partID] = mid
			counts[mid]++
			if counts[mid] == limit {
				c.retire(mid)
			}
			continue
		}
		// The owner of the starting position is full. Take the first position
		// after it that still has room, wrapping around once.
		pos := c.dsuFind(c.partStart[partID])
		if pos == int32(n) {
			pos = c.dsuFind(0)
			if pos == int32(n) {
				// We checked all positions on the ring. None of them has free
				// space. User needs to decrease the partition count, increase
				// the member count or increase the load factor.
				panic("not enough room to distribute partitions")
			}
		}
		mid = c.sortedOwner[pos]
		parts[partID] = mid
		counts[mid]++
		if counts[mid] == limit {
			c.retire(mid)
		}
	}
}

// emptyPartitions clears the table. It is used when no member can own a
// partition.
func (c *Consistent) emptyPartitions() {
	for i := range c.partitions {
		c.partitions[i] = -1
	}
	for i := range c.loadCounts {
		c.loadCounts[i] = 0
	}
}

// DefaultReplicaKey builds the ring key of a virtual node. The index comes first,
// then a colon, then the member name. This order keeps the two parts apart.
// See https://github.com/buraksezer/consistent/issues/17
func DefaultReplicaKey(name string, idx int) []byte {
	return []byte(fmt.Sprintf("%d:%s", idx, name))
}

// ringRoom makes sure both ring scratch buffers hold need entries without
// allocating.
func (c *Consistent) ringRoom(need int) {
	if cap(c.ringBufH) >= need {
		return
	}
	// The buffer that becomes the ring next is the buffer the previous call
	// left behind, and the call after this one needs one more entry. Allocate
	// room for both, so a run of changes reuses its memory.
	c.ringBufH = make([]uint64, 0, 2*need)
	c.ringBufO = make([]int32, 0, 2*need)
}

// ringInsert merges the virtual nodes of a member into the sorted ring. hashes
// is sorted and may contain equal values.
func (c *Consistent) ringInsert(hashes []uint64, owner int32) {
	n := len(c.sortedSet)
	c.ringRoom(n + len(hashes))
	hbuf := c.ringBufH[:0]
	obuf := c.ringBufO[:0]

	i, j := 0, 0
	for i < n || j < len(hashes) {
		switch {
		case j == len(hashes) || (i < n && c.sortedSet[i] < hashes[j]):
			// A position that only the existing ring has.
			hbuf = append(hbuf, c.sortedSet[i])
			obuf = append(obuf, c.sortedOwner[i])
			i++
		case i == n || hashes[j] < c.sortedSet[i]:
			// A new position. Equal hashes of one member collapse into it.
			h := hashes[j]
			for j < len(hashes) && hashes[j] == h {
				j++
			}
			hbuf = append(hbuf, h)
			obuf = append(obuf, owner)
			c.ring[h] = c.memberByIndex[owner]
		default:
			// The ring already has this hash. Keep as many positions as the ring
			// and the new member had together, so no virtual node is lost. All
			// of them belong to one member.
			h := hashes[j]
			win := c.sortedOwner[i]
			var have, added int
			for i < n && c.sortedSet[i] == h {
				i++
				have++
			}
			for j < len(hashes) && hashes[j] == h {
				j++
				added++
			}
			if win != owner {
				// The greater name owns a shared position. This keeps the ring a
				// function of the member set instead of of the call order.
				if c.memberNames[win] < c.memberNames[owner] {
					win = owner
				}
			}
			for k := 0; k < have+added; k++ {
				hbuf = append(hbuf, h)
				obuf = append(obuf, win)
			}
			c.ring[h] = c.memberByIndex[win]
		}
	}
	c.sortedSet, c.ringBufH = hbuf, c.sortedSet[:0]
	c.sortedOwner, c.ringBufO = obuf, c.sortedOwner[:0]
}

// ringRemove drops the virtual nodes of a member. A position of the departing
// member is dropped, or handed to the live member that shares it. Positions of
// the other members keep their place, so the ring stays sorted.
func (c *Consistent) ringRemove(owner int32) {
	n := len(c.sortedSet)
	c.ringRoom(n)
	hbuf := c.ringBufH[:0]
	obuf := c.ringBufO[:0]
	for i := 0; i < n; i++ {
		h := c.sortedSet[i]
		o := c.sortedOwner[i]
		if o == owner {
			// This position belongs to the departing member. When the ring map
			// still holds a live member for it, that member takes it over.
			if winner, ok := c.ring[h]; ok {
				if idx, ok := c.memberIdx[winner.String()]; ok {
					hbuf = append(hbuf, h)
					obuf = append(obuf, idx)
				}
			}
			continue
		}
		hbuf = append(hbuf, h)
		obuf = append(obuf, o)
	}
	c.sortedSet, c.ringBufH = hbuf, c.sortedSet[:0]
	c.sortedOwner, c.ringBufO = obuf, c.sortedOwner[:0]
}

func (c *Consistent) add(member Member) {
	name := member.String()
	var idx int32
	if n := len(c.freeIdx); n > 0 {
		// Take the index a removed member left behind, so the member lists do
		// not grow over a long run of changes.
		idx = c.freeIdx[n-1]
		c.freeIdx = c.freeIdx[:n-1]
		c.memberByIndex[idx] = member
		c.memberNames[idx] = name
		c.loadCounts[idx] = 0
		c.posHead[idx] = -1
	} else {
		idx = int32(len(c.memberByIndex))
		c.memberByIndex = append(c.memberByIndex, member)
		c.memberNames = append(c.memberNames, name)
		c.loadCounts = append(c.loadCounts, 0)
		c.posHead = append(c.posHead, -1)
	}
	c.memberIdx[name] = idx
	// Storing member at this map is useful to find backup members of a partition.
	c.members[name] = member

	rep := int(c.replicaSlots)
	off := int(idx) * rep
	if off+rep > len(c.replicaHashes) {
		c.replicaHashes = append(c.replicaHashes, make([]uint64, off+rep-len(c.replicaHashes))...)
	}
	hashes := c.replicaHashes[off : off+rep]
	for i := range hashes {
		hashes[i] = c.hasher.Sum64(c.config.ReplicaKey(name, i))
	}
	sort.Slice(hashes, func(i, j int) bool {
		return hashes[i] < hashes[j]
	})
	c.ringInsert(hashes, idx)
}

// Add adds a new member to the consistent hash circle.
func (c *Consistent) Add(member Member) {
	c.mu.Lock()
	defer c.mu.Unlock()

	if _, ok := c.members[member.String()]; ok {
		// We already have this member. Quit immediately.
		return
	}
	c.add(member)
	c.rebuildPartitions()
}

// Remove removes a member from the consistent hash circle.
func (c *Consistent) Remove(name string) {
	c.mu.Lock()
	defer c.mu.Unlock()

	idx, ok := c.memberIdx[name]
	if !ok {
		// There is no member with that name. Quit immediately.
		return
	}

	rep := int32(c.replicaSlots)
	off := idx * rep
	for _, h := range c.replicaHashes[off : off+rep] {
		if owner, ok := c.ring[h]; ok && owner.String() == name {
			delete(c.ring, h)
		}
	}
	c.ringRemove(idx)
	delete(c.members, name)
	delete(c.memberIdx, name)
	c.memberByIndex[idx] = nil
	c.memberNames[idx] = ""
	c.freeIdx = append(c.freeIdx, idx)

	c.rebuildPartitions()
}

// LoadDistribution exposes load distribution of members. The value of a member
// is the number of partitions it owns.
func (c *Consistent) LoadDistribution() map[string]float64 {
	c.mu.RLock()
	defer c.mu.RUnlock()

	// Create a thread-safe copy
	res := make(map[string]float64)
	for idx, member := range c.memberByIndex {
		if member == nil || c.loadCounts[idx] == 0 {
			continue
		}
		res[member.String()] = float64(c.loadCounts[idx])
	}
	return res
}

// FindPartitionID returns partition id for given key.
func (c *Consistent) FindPartitionID(key []byte) int {
	hkey := c.hasher.Sum64(key)
	return int(hkey % c.partitionCount)
}

// GetPartitionOwner returns the owner of the given partition.
func (c *Consistent) GetPartitionOwner(partID int) Member {
	c.mu.RLock()
	defer c.mu.RUnlock()

	return c.getPartitionOwner(partID)
}

// getPartitionOwner returns the owner of the given partition. It's not thread-safe.
func (c *Consistent) getPartitionOwner(partID int) Member {
	if partID < 0 || partID >= len(c.partitions) {
		return nil
	}
	idx := c.partitions[partID]
	if idx < 0 {
		return nil
	}
	// Create a thread-safe copy of member and return it.
	return c.memberByIndex[idx]
}

// LocateKey finds a home for the given key.
func (c *Consistent) LocateKey(key []byte) Member {
	partID := c.FindPartitionID(key)
	return c.GetPartitionOwner(partID)
}

func (c *Consistent) getClosestN(partID, count int) ([]Member, error) {
	c.mu.RLock()
	defer c.mu.RUnlock()

	var res []Member
	if count > len(c.members) {
		return res, ErrInsufficientMemberCount
	}
	// GetClosestNForPartition takes the partition id from the caller. An id out
	// of range has no owner. The code below would call String on a nil owner.
	if partID < 0 || partID >= int(c.partitionCount) {
		return res, ErrPartitionNotFound
	}

	var ownerKey uint64
	owner := c.getPartitionOwner(partID)
	// Hash and sort all the names.
	var keys []uint64
	kmems := make(map[uint64]Member)
	for name, member := range c.members {
		key := c.hasher.Sum64([]byte(name))
		if name == owner.String() {
			ownerKey = key
		}
		keys = append(keys, key)
		kmems[key] = member
	}
	sort.Slice(keys, func(i, j int) bool {
		return keys[i] < keys[j]
	})

	// Find the key owner
	idx := 0
	for idx < len(keys) {
		if keys[idx] == ownerKey {
			key := keys[idx]
			res = append(res, kmems[key])
			break
		}
		idx++
	}

	// Find the closest(replica owners) members.
	for len(res) < count {
		idx++
		if idx >= len(keys) {
			idx = 0
		}
		key := keys[idx]
		res = append(res, kmems[key])
	}
	return res, nil
}

// GetClosestN returns the closest N member to a key in the hash ring.
// This may be useful to find members for replication.
func (c *Consistent) GetClosestN(key []byte, count int) ([]Member, error) {
	partID := c.FindPartitionID(key)
	return c.getClosestN(partID, count)
}

// GetClosestNForPartition returns the closest N member for a given partition.
// This may be useful to find members for replication. It returns
// ErrPartitionNotFound if partID is out of range.
func (c *Consistent) GetClosestNForPartition(partID, count int) ([]Member, error) {
	return c.getClosestN(partID, count)
}
