// Vorbis decoder written in Rust
//
// Copyright (c) 2016 est31 <MTest31@outlook.com>
// and contributors. All rights reserved.
// Licensed under MIT license, or Apache 2 license,
// at your option. Please see the LICENSE file
// attached to this source distribution for details.

/*!
Huffman tree unpacking and traversal

This mod contains the `VorbisHuffmanTree` struct which
can be loaded from the `codebook_codeword_lengths` array
specified for each codebook in the vorbis setup header.

Once decoding is happening, you are more interested in
the `VorbisHuffmanIter` struct which provides you with
facilities to load a value bit by bit.

The tree is stored as a compact arena of nodes instead of
a graph of heap allocated `HuffTree` boxes: building a codebook
with a million entries used to perform about two million
separate allocations, which dominated both heap traffic and
CPU time for large (but valid) codebooks.
*/

/// Sentinel stored in `TrieBuilder::payload` for inner nodes
/// (and in the tree's payload array for non-leaf nodes).
const NO_PAYLOAD :u32 = u32::MAX;
/// Sentinel for absent child pointers. Node indices are far
/// below `u32::MAX` for any codebook this decoder accepts.
const NO_CHILD :u32 = u32::MAX;

/// Hard cap on the number of trie nodes built for one codebook.
/// A valid Vorbis codebook with `n` used entries forms a full
/// binary tree with `2n - 1` nodes, and the header parser limits
/// the number of entries far below this. The cap only stops
/// pathological length arrays from exhausting memory while the
/// tree is being built; hitting it results in a header error.
const MAX_TRIE_NODES :usize = 6_000_000;

/// Mutable arena for the tree under construction.
///
/// Node `0` is the root. Each node has a payload (only meaningful
/// for leaves), two child indices (`NO_CHILD` when absent) and
/// the `even_childs` flag used by the insertion algorithm.
struct TrieBuilder {
	payload :Vec<u32>,
	child0 :Vec<u32>,
	child1 :Vec<u32>,
	even_childs :Vec<u8>,
}

impl TrieBuilder {
	fn with_capacity(cap :usize) -> Self {
		let mut b = TrieBuilder {
			payload : Vec::with_capacity(cap),
			child0 : Vec::with_capacity(cap),
			child1 : Vec::with_capacity(cap),
			even_childs : Vec::with_capacity(cap),
		};
		// Root node.
		b.push_node(true, NO_PAYLOAD);
		return b;
	}

	fn node_count(&self) -> usize {
		self.payload.len()
	}

	fn push_node(&mut self, even_childs :bool, payload :u32) -> u32 {
		let id = self.payload.len() as u32;
		self.payload.push(payload);
		self.child0.push(NO_CHILD);
		self.child1.push(NO_CHILD);
		self.even_childs.push(if even_childs { 1 } else { 0 });
		return id;
	}

	/// Returns whether the addition was successful.
	///
	/// This is a line-by-line port of the old `HuffTree::insert_rec`
	/// algorithm, with heap boxes replaced by arena indices, so that
	/// the exact same code-to-payload assignment is produced.
	fn insert_rec(&mut self, node :u32, payload :u32, depth :u8) -> bool {
		if self.node_count() >= MAX_TRIE_NODES {
			return false;
		}
		let node_us = node as usize;
		if self.payload[node_us] != NO_PAYLOAD {
			// OCCUPIED AS LEAF
			return false;
		}
		if depth == 0 {
			// The old code rejected this when either child was present:
			// `if !(self.l.is_none() && self.r.is_none()) { return false; }`.
			if self.child0[node_us] != NO_CHILD || self.child1[node_us] != NO_CHILD {
				// INNER NODE
				return false;
			}
			self.payload[node_us] = payload;
			return true;
		}
		if self.even_childs[node_us] != 0 {
			// HAS EVEN CHILDS
			if self.child0[node_us] != NO_CHILD {
				return false;
			}
			let new_node = self.push_node(true, NO_PAYLOAD);
			self.insert_rec(new_node, payload, depth - 1);
			self.child0[node_us] = new_node;
			self.even_childs[node_us] = 0;
			return true;
		} else {
			// HAS NOT EVEN CHILDS
			// First try left branch.
			let left = self.child0[node_us];
			// The old code did `self.l.as_mut().unwrap()` here:
			// a node with even_childs == false always has a left child.
			if left != NO_CHILD && self.even_childs[left as usize] == 0 {
				if self.insert_rec(left, payload, depth - 1) {
					let right_even = match self.child1[node_us] {
						right if right != NO_CHILD => self.even_childs[right as usize] != 0,
						_ => false,
					};
					self.even_childs[node_us] =
						if self.even_childs[left as usize] != 0 && right_even { 1 } else { 0 };
					return true;
				}
			}
			// Left sub tree was either full or leaf.
			// Therefore, put it in the right branch now.
			// As left has even_childs == true, right causes
			// us to have even_childs == false.
			return match self.child1[node_us] {
				right if right != NO_CHILD => {
					let success = self.insert_rec(right, payload, depth - 1);
					self.even_childs[node_us] =
						if self.even_childs[left as usize] != 0 &&
							self.even_childs[right as usize] != 0 { 1 } else { 0 };
					success
				},
				NO_CHILD => {
					let new_node = self.push_node(true, NO_PAYLOAD);
					let success = self.insert_rec(new_node, payload, depth - 1);
					self.even_childs[node_us] =
						if self.even_childs[left as usize] != 0 &&
							self.even_childs[new_node as usize] != 0 { 1 } else { 0 };
					self.child1[node_us] = new_node;
					success
				}
				_ => unreachable!(),
			};
		}
	}

	/// Fills the 256-entry unrolled lookup table by pre-order traversal,
	/// mirroring the old `uroll_traverse`. `hint` values are arena node
	/// indices that `VorbisHuffmanIter` can resume at.
	fn uroll_traverse(&self, node :u32, prefix :u32, prefix_idx :u8,
			unrolled_entries :&mut [UnrolledLookupEntry; 256]) {
		if node == NO_CHILD {
			return;
		}
		let node_us = node as usize;
		let has_children = self.child0[node_us] != NO_CHILD || self.child1[node_us] != NO_CHILD;

		if has_children {
			// There are children. We'd like to recurse deeper. Can we?
			if prefix_idx == 8 {
				// The tree is too deep for the 8-bit table.
				unrolled_entries[prefix as usize] =
					UnrolledLookupEntry::InconclusiveWithHint(node);
			} else {
				// Recurse deeper.
				self.uroll_traverse(self.child0[node_us],
					prefix + (0 << prefix_idx), prefix_idx + 1, unrolled_entries);
				self.uroll_traverse(self.child1[node_us],
					prefix + (1 << prefix_idx), prefix_idx + 1, unrolled_entries);
			}
		} else {
			// No children, fill the entries in the range according to
			// the prefix we have.
			let payload = self.payload[node_us];
			let it = 1u32 << prefix_idx;
			let mut i = prefix as usize;
			for _ in 1 .. (1u16 << (8 - prefix_idx)) {
				unrolled_entries[i] =
					UnrolledLookupEntry::HasEntry(prefix_idx, payload);
				i += it as usize;
			}
		}
	}
}

#[derive(Debug)]
pub enum HuffmanError {
	Overspecified,
	Underpopulated,
	InvalidSingleEntry,
}

#[derive(Clone, Copy)]
enum UnrolledLookupEntry {
	/// The specified entry was found in the lookup array
	///
	/// First param: offset by which to advance the reader
	/// Second param: the payload
	HasEntry(u8, u32),
	/// Seems the given input is inconclusive and not complete yet.
	///
	/// The argument contains a hint that is a node index inside the
	/// tree to help to advance the reader.
	InconclusiveWithHint(u32),
	/// Seems the given input is inconclusive and not complete yet.
	Inconclusive,
}

pub enum PeekedDataLookupResult<'l> {
	/// The supplied info is not enough to result in a payload directly.
	///
	/// First param is the number of bits to advance.
	/// The returned iterator has state up to the count of bits that could be used.
	Iter(u8, VorbisHuffmanIter<'l>),
	/// The supplied info is enough to map to a payload
	///
	/// First param is the number of bits to advance. Second is payload.
	PayloadFound(u8, u32),
}

/// Huffman tree representation
#[derive(Clone)]
pub struct VorbisHuffmanTree {
	// Compact binary trie, node 0 is the root.
	// `payload[node]` is the leaf payload for leaf nodes and NO_PAYLOAD
	// for inner nodes. `child0`/`child1` hold the node reached by a
	// 0 / 1 bit respectively, or NO_CHILD.
	payload :Vec<u32>,
	child0 :Vec<u32>,
	child1 :Vec<u32>,

	unrolled_entries :[UnrolledLookupEntry; 256],
}

impl VorbisHuffmanTree {
	/// Constructs a new `VorbisHuffmanTree` instance from the passed array,
	/// like the vorbis spec demands.
	///
	/// Returns the resulting tree if the array results in a valid (neither
	/// underspecified nor overspecified) tree.
	pub fn load_from_array(codebook_codeword_lengths :&[u8]) -> Result<VorbisHuffmanTree, HuffmanError> {
		let cnt = codebook_codeword_lengths.iter().filter(|&&l| l != 0).count();

		// An all-zero length list describes a codebook without any codeword.
		// The previous implementation built an empty serialized tree whose
		// traversal indexed out of bounds; reject it as an underpopulated
		// header instead so that header parsing reports a BadHeader error.
		if cnt == 0 {
			return Err(HuffmanError::Underpopulated);
		}

		// Single entry codebook special handling
		if cnt == 1 {
			let decoded = codebook_codeword_lengths.iter()
				.position(|&l| l != 0).unwrap() as u32;
			let encoded_len = codebook_codeword_lengths[decoded as usize];
			if encoded_len == 1 {
				// Return a tree that returns `decoded` for any single bit input.
				// Root (node 0) has both children pointing at the leaf (node 1).
				let payload = vec![NO_PAYLOAD, decoded];
				let child0 = vec![1, NO_CHILD];
				let child1 = vec![1, NO_CHILD];
				return Ok(VorbisHuffmanTree {
					payload,
					child0,
					child1,
					unrolled_entries :[
						UnrolledLookupEntry::HasEntry(1, decoded); 256
					],
				});
			} else {
				// Single entry codebooks must have 1 as their only length entry
				return Err(HuffmanError::InvalidSingleEntry);
			}
		}

		// For a complete binary tree with `cnt` leaves there are
		// `2*cnt - 1` nodes; reserve that many up front so that building
		// a large codebook performs no Vec growth/realloc traffic.
		let mut builder = TrieBuilder::with_capacity(cnt.saturating_mul(2).saturating_add(1));
		for (i, &codeword_length) in codebook_codeword_lengths.iter().enumerate() {
			if codeword_length == 0 {
				continue;
			}
			if !builder.insert_rec(0, i as u32, codeword_length) {
				// Overspecified, can't be put into tree
				return Err(HuffmanError::Overspecified);
			}
		}

		if builder.even_childs[0] == 0 {
			// Underpopulated
			return Err(HuffmanError::Underpopulated);
		}

		// Generate the unrolled entries array by pre_order traversal.
		// This gives us a speedup over walking the trie as reading the
		// unrolled entries should involve less branching and less lookups.
		let mut unrolled_entries = [UnrolledLookupEntry::Inconclusive; 256];
		builder.uroll_traverse(0, 0, 0, &mut unrolled_entries);

		// Now we are done, return the result.
		return Ok(VorbisHuffmanTree {
			payload : builder.payload,
			child0 : builder.child0,
			child1 : builder.child1,
			unrolled_entries,
		});
	}

	/// Returns an iterator over this tree.
	pub fn iter<'l>(&'l self) -> VorbisHuffmanIter<'l> {
		return VorbisHuffmanIter { tree : self, pos : 0 };
	}

	/// Resolves a given number of peeked bits.
	///
	/// Returns whether the data given is enough to uniquely identify a
	/// tree element, or whether only an iterator that's progressed by
	/// a given amount can be returned. Also, info is returned about how
	/// far the reader can be advanced.
	pub fn lookup_peeked_data<'l>(&'l self, bit_count :u8, peeked_data :u32)
			-> PeekedDataLookupResult<'l> {
		if bit_count > 8 {
			panic!("Bit count {} larger than allowed 8", bit_count);
		}
		use self::UnrolledLookupEntry::*;
		use self::PeekedDataLookupResult::*;
		return match self.unrolled_entries[peeked_data as usize] {
			// If cnt_to_remove is bigger than bit_count the result is inconclusive.
			// Return in this case.
			HasEntry(cnt_to_remove, payload) if cnt_to_remove <= bit_count
				=> PayloadFound(cnt_to_remove, payload),
			InconclusiveWithHint(hint)
				=> Iter(8, VorbisHuffmanIter { tree : self, pos : hint }),
			_
				=> Iter(0, VorbisHuffmanIter { tree : self, pos : 0 }),
		};
	}
}

/// Iterator on the Huffman tree
pub struct VorbisHuffmanIter<'a> {
	tree :&'a VorbisHuffmanTree,
	pos :u32,
}

impl<'a> VorbisHuffmanIter<'a> {
	/// Iterate one level deeper inside the tree.
	/// Returns `Some(p)` if it encounters a leaf with a payload p,
	/// None if it only processed an inner node.
	///
	/// If this function encounters a leaf, it automatically resets
	/// the iterator to its starting state.
	///
	/// A missing child (which cannot happen for a tree that passed
	/// `load_from_array` validation, but can be reached with a corrupt
	/// bitstream through the hint/resume paths) is reported as an inner
	/// step; the bit reader then runs out of bits and the packet is
	/// rejected instead of indexing out of bounds.
	pub fn next(&mut self, bit :bool) -> Option<u32> {
		let node = self.pos as usize;
		let child = if bit {
			self.tree.child1[node]
		} else {
			self.tree.child0[node]
		};
		if child == NO_CHILD {
			return None;
		}
		self.pos = child;
		match self.tree.payload[child as usize] {
			NO_PAYLOAD => {
				// child has children
				return None;
			}
			payload => {
				// child has no children, it's a leaf
				self.pos = 0;
				return Some(payload);
			}
		}
	}
}

#[cfg(test)]
impl VorbisHuffmanTree {
	fn iter_test(&self, path :u32, path_len :u8, expected_val :u32) {
		let mut itr = self.iter();
		for i in 1 .. path_len {
			assert_eq!(itr.next((path & (1 << (path_len - i))) != 0), None);
		}
		assert_eq!(itr.next((path & 1) != 0), Some(expected_val));
	}
}

#[test]
fn test_huffman_tree() {
	// Official example from the vorbis spec section 3.2.1
	let tree = VorbisHuffmanTree::load_from_array(&[2, 4, 4, 4, 4, 2, 3, 3]).unwrap();

	tree.iter_test(0b00, 2, 0);
	tree.iter_test(0b0100, 4, 1);
	tree.iter_test(0b0101, 4, 2);
	tree.iter_test(0b0110, 4, 3);
	tree.iter_test(0b0111, 4, 4);
	tree.iter_test(0b10, 2, 5);
	tree.iter_test(0b110, 3, 6);
	tree.iter_test(0b111, 3, 7);

	// Some other example
	// we mostly test the length (max 32) here
	VorbisHuffmanTree::load_from_array(&[
		1,   2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15, 16,
		17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 32]).unwrap();
}

#[test]
fn test_issue_8() {
	// regression test for issue 8
	// make sure that it doesn't panic.
	let _ = VorbisHuffmanTree::load_from_array(&[0; 625]);
}

#[test]
fn test_all_zero_book_is_rejected() {
	// An all-zero length list describes an unusable codebook; it must be
	// rejected at header load time rather than panicking during decoding.
	assert!(VorbisHuffmanTree::load_from_array(&[0; 100]).is_err());
	assert!(VorbisHuffmanTree::load_from_array(&[]).is_err());
}

#[test]
fn test_under_over_spec() {
	// All trees base on the official example from the vorbis spec section 3.2.1
	// but with modifications to under- or overspecify them

	// underspecified
	let tree = VorbisHuffmanTree::load_from_array(&[2, 4, 4, 4, 4, 2, 3/*, 3*/]);
	assert!(tree.is_err());

	// underspecified
	let tree = VorbisHuffmanTree::load_from_array(&[2, 4, 4, 4, /*4,*/ 2, 3, 3]);
	assert!(tree.is_err());

	// overspecified
	let tree = VorbisHuffmanTree::load_from_array(&[2, 4, 4, 4, 4, 2, 3, 3/*]*/,3]);
	assert!(tree.is_err());
}

#[test]
fn test_single_entry_huffman_tree() {
	// Special testing for single entry codebooks, as required by the vorbis spec
	let tree = VorbisHuffmanTree::load_from_array(&[1]).unwrap();
	tree.iter_test(0b0, 1, 0);
	tree.iter_test(0b1, 1, 0);

	let tree = VorbisHuffmanTree::load_from_array(&[0, 0, 1, 0]).unwrap();
	tree.iter_test(0b0, 1, 2);
	tree.iter_test(0b1, 1, 2);

	let tree = VorbisHuffmanTree::load_from_array(&[2]);
	assert!(tree.is_err());
}

#[test]
fn test_unordered_huffman_tree() {
	// Reordered the official example from the vorbis spec section 3.2.1
	//
	// Ensuring that unordered huffman trees work as well is important
	// because the spec does not disallow them, and unordered
	// huffman trees appear in "the wild".
	let tree = VorbisHuffmanTree::load_from_array(&[2, 4, 4, 2, 4, 4, 3, 3]).unwrap();

	tree.iter_test(0b00, 2, 0);
	tree.iter_test(0b0100, 4, 1);
	tree.iter_test(0b0101, 4, 2);
	tree.iter_test(0b10, 2, 3);
	tree.iter_test(0b0110, 4, 4);
	tree.iter_test(0b0111, 4, 5);
	tree.iter_test(0b110, 3, 6);
	tree.iter_test(0b111, 3, 7);
}

#[test]
fn test_extracted_huffman_tree() {
	// Extracted from a real-life vorbis file.
	VorbisHuffmanTree::load_from_array(&[
		5,  6, 11, 11, 11, 11, 10, 10, 12, 11,  5,  2, 11,  5,  6,  6,
		7,  9, 11, 13, 13, 10,  7, 11,  6,  7,  8,  9, 10, 12, 11,  5,
		11, 6,  8,  7,  9, 11, 14, 15, 11,  6,  6,  8,  4,  5,  7,  8,
		10,13, 10,  5,  7,  7,  5,  5,  6,  8, 10, 11, 10,  7,  7,  8,
		6,  5,  5,  7,  9,  9, 11,  8,  8, 11,  8,  7,  6,  6,  7,  9,
		12,11, 10, 13,  9,  9,  7,  7,  7,  9, 11, 13, 12, 15, 12, 11,
		9,  8,  8,  8]).unwrap();
}
