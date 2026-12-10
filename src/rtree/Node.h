/******************************************************************************
 * Project:  libspatialindex - A C++ library for spatial indexing
 * Author:   Marios Hadjieleftheriou, mhadji@gmail.com
 ******************************************************************************
 * Copyright (c) 2002, Marios Hadjieleftheriou
 *
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
******************************************************************************/

#pragma once

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"

namespace SpatialIndex
{
	namespace RTree
	{
		class RTree;
		class Leaf;
		class Index;
		class Node;

		typedef Tools::PoolPointer<Node> NodePtr;

		// Vector-backed page-id stack: unlike the deque-backed std::stack
		// default, its buffer is reusable and it avoids a heap allocation
		// per insert. The insert path pushes/pops only page ids here.
		typedef std::stack<id_type, std::vector<id_type> > id_stack;

		class Node : public SpatialIndex::INode
		{
		public:
			~Node() override;

			//
			// Tools::IObject interface
			//
			Tools::IObject* clone() override;

			//
			// Tools::ISerializable interface
			//
			uint32_t getByteArraySize() override;
			void loadFromByteArray(const uint8_t* data) override;
			void storeToByteArray(uint8_t** data, uint32_t& len) override;
			// Serialize into the node's reusable buffer; returns its pointer and
			// length. The pointer is valid until the next call on this node.
			uint8_t* storeToReusableBuffer(uint32_t& len);
			uint8_t* storeBody(uint8_t* ptr) const;

			//
			// SpatialIndex::IEntry interface
			//
			id_type getIdentifier() const override;
			void getShape(IShape** out) const override;

			//
			// SpatialIndex::INode interface
			//
			uint32_t getChildrenCount() const override;
			id_type getChildIdentifier(uint32_t index)  const override;
			void getChildShape(uint32_t index, IShape** out)  const override;
                        void getChildData(uint32_t index, uint32_t& length, uint8_t** data) const override;
			uint32_t getLevel() const override;
			bool isIndex() const override;
			bool isLeaf() const override;

		private:
			Node();
			Node(RTree* pTree, id_type id, uint32_t level, uint32_t capacity);

			virtual Node& operator=(const Node&);

			virtual void insertEntry(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id);
			virtual void deleteEntry(uint32_t index);

			// Acquire a Region from the tree pool that is initialized for this
			// tree's dimension. Fresh pooled regions get initialized once;
			// reused ones already have matching storage.
			RegionPtr acquireRegion();
			// Copy the bounds of r into an acquired, dimension-ready Region.
			RegionPtr acquireRegionCopy(const Region& r);
			// Fill child slot s with a copy of r's bounds, reusing the Region
			// already held by the slot when the node is recycled from a pool.
			void setChildRegion(uint32_t s, const Region& r);
			// Recompute m_nodeMBR as the combination of all child MBRs in a
			// single child pass (the dimension/child loops are fused). Bit-for
			// bit identical to the dimension-outer formulation because min/max
			// only select an operand and perform no arithmetic.
			void recomputeNodeMBR();

			virtual bool insertData(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, id_stack& pathBuffer, uint8_t* overflowTable);
			virtual void reinsertData(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, std::vector<uint32_t>& reinsert, std::vector<uint32_t>& keep);

			virtual void rtreeSplit(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, std::vector<uint32_t>& group1, std::vector<uint32_t>& group2);
			virtual void rstarSplit(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, std::vector<uint32_t>& group1, std::vector<uint32_t>& group2);

			virtual void pickSeeds(uint32_t& index1, uint32_t& index2);

			virtual void condenseTree(std::stack<NodePtr>& toReinsert, id_stack& pathBuffer, NodePtr& ptrThis);

			virtual NodePtr chooseSubtree(const Region& mbr, uint32_t level, id_stack& pathBuffer) = 0;
			virtual NodePtr findLeaf(const Region& mbr, id_type id, id_stack& pathBuffer) = 0;

			virtual void split(uint32_t dataLength, uint8_t* pData, Region& mbr, id_type id, NodePtr& left, NodePtr& right) = 0;

			RTree* m_pTree{nullptr};
				// Parent of all nodes.

			uint32_t m_level{0};
				// The level of the node in the tree.
				// Leaves are always at level 0.

			id_type m_identifier{-1};
				// The unique ID of this node.

			uint32_t m_children{0};
				// The number of children pointed by this node.

			uint32_t m_capacity{0};
				// Specifies the node capacity.

			Region m_nodeMBR;
				// The minimum bounding region enclosing all data contained in the node.

			uint8_t** m_pData{nullptr};
				// The data stored in the node.

			RegionPtr* m_ptrMBR{nullptr};
				// The corresponding data MBRs.

			id_type* m_pIdentifier{nullptr};
				// The corresponding data identifiers.

			uint32_t* m_pDataLength{nullptr};

			uint32_t m_totalDataLength{0};

			// Reusable serialization scratch for RTree::writeNode, so repeated
			// writes of a pooled node do not allocate a fresh byte array.
			std::vector<uint8_t> m_serialized;


			// Value variant of RstarSplitEntry, used by the allocation-free
			// rstarSplit() fast path.
			struct SplitItem
			{
				Region* m_pRegion;
				uint32_t m_index;
				uint32_t m_sortDim;

				static int compareLow(const void* pv1, const void* pv2)
				{
					const SplitItem* pe1 = static_cast<const SplitItem*>(pv1);
					const SplitItem* pe2 = static_cast<const SplitItem*>(pv2);

					assert(pe1->m_sortDim == pe2->m_sortDim);

					if (pe1->m_pRegion->m_pLow[pe1->m_sortDim] < pe2->m_pRegion->m_pLow[pe2->m_sortDim]) return -1;
					if (pe1->m_pRegion->m_pLow[pe1->m_sortDim] > pe2->m_pRegion->m_pLow[pe2->m_sortDim]) return 1;
					return 0;
				}

				static int compareHigh(const void* pv1, const void* pv2)
				{
					const SplitItem* pe1 = static_cast<const SplitItem*>(pv1);
					const SplitItem* pe2 = static_cast<const SplitItem*>(pv2);

					assert(pe1->m_sortDim == pe2->m_sortDim);

					if (pe1->m_pRegion->m_pHigh[pe1->m_sortDim] < pe2->m_pRegion->m_pHigh[pe2->m_sortDim]) return -1;
					if (pe1->m_pRegion->m_pHigh[pe1->m_sortDim] > pe2->m_pRegion->m_pHigh[pe2->m_sortDim]) return 1;
					return 0;
				}
			}; // SplitItem

			struct ReinsertItem
			{
				uint32_t m_index;
				double m_dist;

				static int compare(const void* pv1, const void* pv2)
				{
					const ReinsertItem* pe1 = static_cast<const ReinsertItem*>(pv1);
					const ReinsertItem* pe2 = static_cast<const ReinsertItem*>(pv2);
					if (pe1->m_dist < pe2->m_dist) return -1;
					if (pe1->m_dist > pe2->m_dist) return 1;
					return 0;
				}
			};

			// Value candidate for Index::findLeastOverlap, kept in reusable
			// node scratch so the level-1 subtree choice does not allocate
			// on every insert.
			struct OverlapCandidate
			{
				uint32_t m_index;
				double m_enlargement;
				double m_oa;
				double* m_combinedLow;
				double* m_combinedHigh;

				static int compareEntries(const void* pv1, const void* pv2)
				{
					const OverlapCandidate* pe1 = static_cast<const OverlapCandidate*>(pv1);
					const OverlapCandidate* pe2 = static_cast<const OverlapCandidate*>(pv2);
					if (pe1->m_enlargement < pe2->m_enlargement) return -1;
					if (pe1->m_enlargement > pe2->m_enlargement) return 1;
					return 0;
				}
			};

			// Reusable scratch storage. A split/reinsert completes before any
			// recursive one starts, so per-node members are safe and avoid a
			// heap allocation on every overflow.
			std::vector<SplitItem> m_scratchLow, m_scratchHigh;
			std::vector<double> m_scratchPreLow, m_scratchPreHigh, m_scratchSufLow, m_scratchSufHigh;
			std::vector<ReinsertItem> m_scratchReinsert;
			std::vector<double> m_scratchCenter;

			// Forced-reinsert scratch. Holds the entries being removed until
			// they are re-inserted, and a temporary copy of the kept entries
			// used to compact the node's own child arrays in place. All are
			// grown lazily to node capacity and reused across overflows.
			std::vector<uint8_t*> m_reinsertData, m_keepData;
			std::vector<RegionPtr> m_reinsertMBR, m_keepMBR;
			std::vector<id_type> m_reinsertId, m_keepId;
			std::vector<uint32_t> m_reinsertLen, m_keepLen;

			// Index::findLeastOverlap scratch (one vector instead of a heap
			// candidate plus two pooled Regions per child, per subtree choice).
			// mutable: pure reusable scratch used by a const subtree lookup.
			mutable std::vector<OverlapCandidate> m_overlapCandidates;
			mutable std::vector<double> m_overlapCombinedLow, m_overlapCombinedHigh;

			// Needed to access protected members without having to cast from Node.
			// It is more efficient than using member functions to access protected members.
			friend class RTree;
			friend class Leaf;
			friend class Index;
			friend class Tools::PointerPool<Node>;
			friend class BulkLoader;
		}; // Node
	}
}
#pragma GCC diagnostic pop
