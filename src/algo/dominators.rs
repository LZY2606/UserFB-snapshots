//! Compute dominators of a control-flow graph.
//!
//! # The Dominance Relation
//!
//! In a directed graph with a root node **R**, a node **A** is said to *dominate* a
//! node **B** iff every path from **R** to **B** contains **A**.
//!
//! The node **A** is said to *strictly dominate* the node **B** iff **A** dominates
//! **B** and **A ≠ B**.
//!
//! The node **A** is said to be the *immediate dominator* of a node **B** iff it
//! strictly dominates **B** and there does not exist any node **C** where **A**
//! dominates **C** and **C** dominates **B**.

use alloc::{vec, vec::Vec};
use core::{cmp::Ordering, hash::Hash, slice};

use hashbrown::HashMap;

use crate::visit::{DfsPostOrder, GraphBase, IntoNeighbors, Visitable, Walker};

/// The dominance relation for some graph and root.
#[derive(Debug, Clone)]
pub struct Dominators<N>
where
    N: Copy + Eq + Hash,
{
    root: N,
    /// All nodes reachable from `root`, in DFS post-order. `nodes[0]` is the
    /// first node finished by the depth-first search and `nodes[len - 1]` is
    /// the root.
    nodes: Vec<N>,
    /// For each entry in `nodes`, the index of its immediate dominator in
    /// `nodes`. The root's immediate dominator is itself.
    idom_idx: Vec<usize>,
    /// Maps a node reachable from the root to its index in `nodes`.
    node_to_idx: HashMap<N, usize>,
    /// The dominator tree's children, flattened: the children of
    /// `nodes[i]` are `children[child_start[i]..child_start[i + 1]]`.
    child_start: Vec<usize>,
    children: Vec<N>,
}

impl<N> Dominators<N>
where
    N: Copy + Eq + Hash,
{
    /// Get the root node used to construct these dominance relations.
    pub fn root(&self) -> N {
        self.root
    }

    /// Get the immediate dominator of the given node.
    ///
    /// Returns `None` for any node that is not reachable from the root, and for
    /// the root itself.
    pub fn immediate_dominator(&self, node: N) -> Option<N> {
        if node == self.root {
            None
        } else {
            self.node_to_idx
                .get(&node)
                .map(|&idx| self.nodes[self.idom_idx[idx]])
        }
    }

    /// Iterate over the given node's strict dominators.
    ///
    /// If the given node is not reachable from the root, then `None` is
    /// returned.
    pub fn strict_dominators(&self, node: N) -> Option<DominatorsIter<'_, N>> {
        if let Some(&idx) = self.node_to_idx.get(&node) {
            // The root has no strict dominators; every other reachable node
            // starts at its immediate dominator.
            let next = if node == self.root {
                None
            } else {
                Some(self.idom_idx[idx])
            };
            Some(DominatorsIter {
                dominators: self,
                next,
            })
        } else {
            None
        }
    }

    /// Iterate over all of the given node's dominators (including the given
    /// node itself).
    ///
    /// If the given node is not reachable from the root, then `None` is
    /// returned.
    pub fn dominators(&self, node: N) -> Option<DominatorsIter<'_, N>> {
        if let Some(&idx) = self.node_to_idx.get(&node) {
            Some(DominatorsIter {
                dominators: self,
                next: Some(idx),
            })
        } else {
            None
        }
    }

    /// Iterate over all nodes immediately dominated by the given node (not
    /// including the given node itself).
    pub fn immediately_dominated_by(&self, node: N) -> DominatedByIter<'_, N> {
        let (start, end) = match self.node_to_idx.get(&node) {
            Some(&idx) => (self.child_start[idx], self.child_start[idx + 1]),
            None => (0, 0),
        };
        DominatedByIter {
            iter: self.children[start..end].iter(),
        }
    }
}

/// Iterator for a node's dominators.
#[derive(Debug, Clone)]
pub struct DominatorsIter<'a, N>
where
    N: 'a + Copy + Eq + Hash,
{
    dominators: &'a Dominators<N>,
    /// Index in `dominators.nodes` of the node to yield next, if any.
    next: Option<usize>,
}

impl<'a, N> Iterator for DominatorsIter<'a, N>
where
    N: 'a + Copy + Eq + Hash,
{
    type Item = N;

    fn next(&mut self) -> Option<Self::Item> {
        let idx = self.next?;
        let node = self.dominators.nodes[idx];
        // The root's immediate dominator is itself; stop after yielding it.
        let idom_idx = self.dominators.idom_idx[idx];
        self.next = if idom_idx == idx { None } else { Some(idom_idx) };
        Some(node)
    }

    fn size_hint(&self) -> (usize, Option<usize>) {
        (0, self.next.map(|_| self.dominators.nodes.len()))
    }
}

/// Iterator for nodes dominated by a given node.
#[derive(Debug, Clone)]
pub struct DominatedByIter<'a, N>
where
    N: 'a + Copy + Eq + Hash,
{
    iter: slice::Iter<'a, N>,
}

impl<'a, N> Iterator for DominatedByIter<'a, N>
where
    N: 'a + Copy + Eq + Hash,
{
    type Item = N;

    fn next(&mut self) -> Option<Self::Item> {
        self.iter.next().copied()
    }
    fn size_hint(&self) -> (usize, Option<usize>) {
        self.iter.size_hint()
    }
}

/// The undefined dominator sentinel, for when we have not yet discovered a
/// node's dominator.
const UNDEFINED: usize = usize::MAX;

/// This is an implementation of the engineered ["Simple, Fast Dominance
/// Algorithm"][0] discovered by Cooper et al.
///
/// This algorithm is **O(|V|²)** where V is the set of nodes, and therefore has slower theoretical running time
/// than the Lengauer-Tarjan algorithm (which is **O(|E| log |V|)** where E is the set of edges). However,
/// Cooper et al found it to be faster in practice on control flow graphs of up
/// to ~30,000 nodes.
///
/// # Arguments
/// * `graph`: a control-flow graph.
/// * `root`: the *root* node of the `graph`.
///
/// # Returns
/// * `Dominators`: the dominance relation for given `graph` and `root`
///   represented by [`struct@Dominators`].
///
/// # Complexity
/// * Time complexity: **O(|V|²)**.
/// * Auxiliary space: **O(|V| + |E|)**.
///
/// where **|V|** is the number of nodes and **|E|** is the number of edges.
///
/// [0]: http://www.hipersoft.rice.edu/grads/publications/dom14.pdf
pub fn simple_fast<G>(graph: G, root: G::NodeId) -> Dominators<G::NodeId>
where
    G: IntoNeighbors + Visitable,
    <G as GraphBase>::NodeId: Eq + Hash,
{
    // Nodes reachable from the root, in DFS post-order.
    let mut post_order = vec![];
    for node in DfsPostOrder::new(graph, root).iter(graph) {
        post_order.push(node);
    }
    let length = post_order.len();
    debug_assert!(length > 0);
    debug_assert!(post_order.last() == Some(&root));

    // From here on out we use indices into `post_order` instead of actual
    // `NodeId`s wherever possible. This greatly improves the performance of
    // this implementation, but we have to pay a little bit of upfront cost to
    // convert our data structures to play along first.

    // Maps a node to its index into `post_order`.
    let mut node_to_post_order_idx = HashMap::with_capacity(length);
    for (idx, &node) in post_order.iter().enumerate() {
        node_to_post_order_idx.insert(node, idx);
    }

    // Predecessors of each node, restricted to reachable nodes, laid out in a
    // single allocation: the predecessors of `post_order[i]` are
    // `predecessors[pred_start[i]..pred_start[i + 1]]`.
    //
    // Collecting them in this flat form avoids allocating one set/vector per
    // node, which used to dominate the allocation count.
    let mut pred_start = vec![0usize; length + 1];
    for &node in post_order.iter() {
        for successor in graph.neighbors(node) {
            if let Some(&succ_idx) = node_to_post_order_idx.get(&successor) {
                pred_start[succ_idx + 1] += 1;
            }
        }
    }
    for idx in 0..length {
        pred_start[idx + 1] += pred_start[idx];
    }
    let mut write_pos = pred_start[..length].to_vec();
    let mut predecessors = vec![0usize; pred_start[length]];
    for (idx, &node) in post_order.iter().enumerate() {
        for successor in graph.neighbors(node) {
            if let Some(&succ_idx) = node_to_post_order_idx.get(&successor) {
                let slot = &mut write_pos[succ_idx];
                predecessors[*slot] = idx;
                *slot += 1;
            }
        }
    }

    let mut dominators = vec![UNDEFINED; length];
    dominators[length - 1] = length - 1;

    let mut changed = true;
    while changed {
        changed = false;

        // Iterate in reverse post order, skipping the root.

        for idx in (0..length - 1).rev() {
            debug_assert!(post_order[idx] != root);

            // Take the intersection of every predecessor's dominator set; that
            // is the current best guess at the immediate dominator for this
            // node.

            let new_idom_idx = {
                let mut preds = predecessors[pred_start[idx]..pred_start[idx + 1]]
                    .iter()
                    .copied()
                    .filter(|&p| dominators[p] != UNDEFINED);
                let new_idom_idx = preds.next().expect(
                    "Because the root is initialized to dominate itself, and is the \
                     first node in every path, there must exist a predecessor to this \
                     node that also has a dominator",
                );
                preds.fold(new_idom_idx, |new_idom_idx, predecessor_idx| {
                    intersect(&dominators, new_idom_idx, predecessor_idx)
                })
            };

            debug_assert!(new_idom_idx < length);

            if new_idom_idx != dominators[idx] {
                dominators[idx] = new_idom_idx;
                changed = true;
            }
        }
    }

    debug_assert!(!dominators.contains(&UNDEFINED));

    // Build the dominator tree's children, flattened into one allocation.
    let mut child_start = vec![0usize; length + 1];
    for (idx, &dominator_idx) in dominators.iter().enumerate() {
        // The root dominates itself but is not its own child.
        if dominator_idx != idx {
            child_start[dominator_idx + 1] += 1;
        }
    }
    for idx in 0..length {
        child_start[idx + 1] += child_start[idx];
    }
    let mut child_write_pos = child_start[..length].to_vec();
    let mut children = vec![post_order[0]; child_start[length]];
    for (idx, &node) in post_order.iter().enumerate() {
        let dominator_idx = dominators[idx];
        if dominator_idx != idx {
            let slot = &mut child_write_pos[dominator_idx];
            children[*slot] = node;
            *slot += 1;
        }
    }

    Dominators {
        root,
        nodes: post_order,
        idom_idx: dominators,
        node_to_idx: node_to_post_order_idx,
        child_start,
        children,
    }
}

fn intersect(dominators: &[usize], mut finger1: usize, mut finger2: usize) -> usize {
    loop {
        match finger1.cmp(&finger2) {
            Ordering::Less => finger1 = dominators[finger1],
            Ordering::Greater => finger2 = dominators[finger2],
            Ordering::Equal => return finger1,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_iter_dominators() {
        // 2 dominates 1, 1 dominates 0 (the root).
        let doms: Dominators<u32> = Dominators {
            root: 0,
            nodes: vec![2, 1, 0],
            idom_idx: vec![1, 2, 2],
            node_to_idx: [(2, 0), (1, 1), (0, 2)].into_iter().collect(),
            child_start: vec![0, 0, 1, 2],
            children: vec![2, 1],
        };

        let all_doms: Vec<_> = doms.dominators(2).unwrap().collect();
        assert_eq!(vec![2, 1, 0], all_doms);

        assert_eq!(None::<()>, doms.dominators(99).map(|_| unreachable!()));

        let strict_doms: Vec<_> = doms.strict_dominators(2).unwrap().collect();
        assert_eq!(vec![1, 0], strict_doms);

        assert_eq!(
            None::<()>,
            doms.strict_dominators(99).map(|_| unreachable!())
        );

        let dom_by: Vec<_> = doms.immediately_dominated_by(1).collect();
        assert_eq!(vec![2], dom_by);
        assert_eq!(None, doms.immediately_dominated_by(99).next());
        assert_eq!(1, doms.immediately_dominated_by(0).count());
    }
}
