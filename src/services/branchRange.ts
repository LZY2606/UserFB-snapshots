/*********************************************
 * Structure-preserving "branch range" selection
 *
 * A branch range joins two insertion gaps inside the math tree,
 * ordered by recursive left-to-right expansion of command child
 * blocks (a fraction's numerator before its denominator, a
 * SupSub's internal blocks in linked order, ...). Unlike the
 * classic MQSelection (which only spans sibling nodes sharing a
 * parent), a branch range may cross command branches: it highlights
 * and deletes only the traversed tails/heads of the endpoint
 * blocks, keeps partially traversed command shells, and removes a
 * command wholesale only when the range covers all of its block
 * boundaries.
 *********************************************/

type BranchPathStep = [number, number];

/**
 * A gap endpoint. `path` walks from the root block: every pair is
 * [zero-based command index in the current block, child-block index
 * of that command]; the final `offset` is the gap between child
 * nodes inside the resolved block (0 = before the first child).
 * The root block itself is addressed by an empty path.
 */
interface BranchEndpointSpec {
  path: BranchPathStep[];
  offset: number;
}

interface ResolvedBranchPoint {
  block: MathBlock;
  offset: number;
}

interface BranchGap {
  block: MathBlock;
  offset: number;
  rank: number;
}

const BRANCH_SELECTED_CLASS = 'mq-branch-selected';

function branchIsNonNegativeInteger(value: unknown): value is number {
  return typeof value === 'number' && Number.isInteger(value) && value >= 0;
}

/** Direct child nodes of a block, in linked-list (left-to-right) order. */
function branchBlockChildren(block: MQNode): MQNode[] {
  const children: MQNode[] = [];
  block.eachChild((child) => {
    children.push(child);
    return undefined;
  });
  return children;
}

/** The ordered MathBlock children of a command (its sub-blocks). */
function branchCommandBlocks(command: MQNode): MathBlock[] {
  const blocks: MathBlock[] = [];
  command.eachChild((child) => {
    if (child instanceof MathBlock) blocks.push(child);
    return undefined;
  });
  return blocks;
}

function branchGapKey(block: MathBlock, offset: number): string {
  return block.id + '#' + offset;
}

function cloneBranchSpec(spec: BranchEndpointSpec): BranchEndpointSpec {
  return {
    path: spec.path.map((step) => [step[0], step[1]] as BranchPathStep),
    offset: spec.offset,
  };
}

/**
 * Resolve a public endpoint descriptor to a live block + gap offset.
 * Throws before any selection state is touched when the path or the
 * offset is invalid.
 */
function resolveBranchEndpoint(
  root: MathBlock,
  spec: BranchEndpointSpec
): ResolvedBranchPoint {
  if (!spec || typeof spec !== 'object') {
    throw new Error('branch range endpoint must be an object { path, offset }');
  }
  const path = spec.path;
  const offset = spec.offset;
  if (!Array.isArray(path)) {
    throw new Error('branch range endpoint path must be an array of [commandIndex, blockIndex] pairs');
  }
  if (!branchIsNonNegativeInteger(offset)) {
    throw new Error('branch range endpoint offset must be a non-negative integer');
  }

  let block: MathBlock = root;
  for (let depth = 0; depth < path.length; depth += 1) {
    const step = path[depth];
    if (
      !Array.isArray(step) ||
      step.length !== 2 ||
      !branchIsNonNegativeInteger(step[0]) ||
      !branchIsNonNegativeInteger(step[1])
    ) {
      throw new Error('invalid branch range path step at depth ' + depth);
    }
    const commandIndex = step[0];
    const blockIndex = step[1];

    const children = branchBlockChildren(block);
    if (commandIndex >= children.length) {
      throw new Error(
        'branch range path command index ' + commandIndex + ' out of range at depth ' + depth
      );
    }
    const command = children[commandIndex];
    const subBlocks = branchCommandBlocks(command);
    if (blockIndex >= subBlocks.length) {
      throw new Error(
        'branch range path child-block index ' + blockIndex + ' out of range at depth ' + depth
      );
    }
    block = subBlocks[blockIndex];
  }

  const childCount = branchBlockChildren(block).length;
  if (offset > childCount) {
    throw new Error('branch range offset ' + offset + ' out of range (block has ' + childCount + ' children)');
  }
  return { block, offset };
}

/**
 * Encode a cursor gap (cursor.parent is the block and [L]/[R] its
 * adjacent children) back into a public path descriptor. Used by the
 * real mouse drag path after coordinate-based `seek`.
 */
function encodeCursorBranchEndpoint(
  root: MathBlock,
  cursor: Cursor
): BranchEndpointSpec {
  const block = cursor.parent as MathBlock;
  const children = branchBlockChildren(block);
  let offset: number;
  if (cursor[L]) {
    const leftIndex = children.indexOf(cursor[L] as MQNode);
    if (leftIndex >= 0) offset = leftIndex + 1;
    else if (cursor[R]) offset = children.indexOf(cursor[R] as MQNode);
    else offset = children.length;
  } else if (cursor[R]) {
    offset = Math.max(0, children.indexOf(cursor[R] as MQNode));
  } else {
    offset = 0;
  }

  const path: BranchPathStep[] = [];
  let current: MathBlock = block;
  let guard = 0;
  while (current !== root) {
    guard += 1;
    if (guard > 10000) throw new Error('branch range path encoding cycle');
    const command = current.parent;
    if (!(command instanceof MathCommand)) {
      throw new Error('branch endpoint block is not owned by a command');
    }
    const parentBlock = command.parent;
    if (!(parentBlock instanceof MathBlock)) {
      throw new Error('branch endpoint command is not contained in a block');
    }
    const blockIndex = branchCommandBlocks(command).indexOf(current);
    const commandIndex = branchBlockChildren(parentBlock).indexOf(command);
    if (blockIndex < 0 || commandIndex < 0) {
      throw new Error('branch endpoint is not linked into the math tree');
    }
    path.unshift([commandIndex, blockIndex]);
    current = parentBlock;
  }
  return { path, offset };
}

/**
 * Total gap order obtained by recursively expanding every command's
 * child blocks left-to-right. Each block contributes gaps 0..n around
 * its direct children; nested command blocks are expanded at the
 * position of their owning command.
 */
function enumerateBranchGaps(root: MathBlock): BranchGap[] {
  const gaps: BranchGap[] = [];
  const visitBlock = (block: MathBlock) => {
    gaps.push({ block, offset: 0, rank: gaps.length });
    let index = 0;
    block.eachChild((node) => {
      const subBlocks = branchCommandBlocks(node);
      for (let i = 0; i < subBlocks.length; i += 1) visitBlock(subBlocks[i]);
      index += 1;
      gaps.push({ block, offset: index, rank: gaps.length });
      return undefined;
    });
  };
  visitBlock(root);
  return gaps;
}

function branchNodeContainsBlock(rootNode: MQNode, block: MathBlock): boolean {
  let current: MQNode | 0 = block as MQNode;
  while (current) {
    if (current === rootNode) return true;
    current = current.parent;
  }
  return false;
}

/**
 * The active branch range for one MathField controller.
 *
 * The range keeps the two endpoint descriptors exactly as passed to
 * `selectBranchRange` (so anchor/head direction survives even when
 * the head is earlier in branch order), plus the live resolved points
 * and the concrete nodes covered by the span.
 */
class BranchRange {
  readonly root: MathBlock;
  readonly anchorSpec: BranchEndpointSpec;
  readonly headSpec: BranchEndpointSpec;
  readonly anchor: ResolvedBranchPoint;
  readonly head: ResolvedBranchPoint;
  /** Direct block-child nodes whose whole segment lies inside the span. */
  readonly nodes: MQNode[] = [];
  /** Commands whose every sub-block boundary is covered by the span. */
  readonly coveredCommands: MathCommand[] = [];
  private highlighted: MQNode[] = [];

  constructor(
    private readonly controller: Controller,
    anchorSpec: BranchEndpointSpec,
    headSpec: BranchEndpointSpec
  ) {
    this.root = controller.root;
    // Resolve both endpoints before the caller swaps any selection state;
    // resolution is purely read-only and throws on bad descriptors.
    this.anchor = resolveBranchEndpoint(this.root, anchorSpec);
    this.head = resolveBranchEndpoint(this.root, headSpec);
    this.anchorSpec = cloneBranchSpec(anchorSpec);
    this.headSpec = cloneBranchSpec(headSpec);
    this.computeCoveredNodes();
  }

  spec(): { anchor: BranchEndpointSpec; head: BranchEndpointSpec } {
    return {
      anchor: cloneBranchSpec(this.anchorSpec),
      head: cloneBranchSpec(this.headSpec),
    };
  }

  private computeCoveredNodes() {
    const gaps = enumerateBranchGaps(this.root);
    const rankOf = new Map<string, number>();
    for (const gap of gaps) {
      rankOf.set(branchGapKey(gap.block, gap.offset), gap.rank);
    }

    const anchorRank = rankOf.get(branchGapKey(this.anchor.block, this.anchor.offset));
    const headRank = rankOf.get(branchGapKey(this.head.block, this.head.offset));
    pray('branch endpoints resolve to enumerated gaps', anchorRank !== undefined && headRank !== undefined);
    const lo = Math.min(anchorRank as number, headRank as number);
    const hi = Math.max(anchorRank as number, headRank as number);

    const blocks: MathBlock[] = [];
    const collectBlocks = (block: MathBlock) => {
      blocks.push(block);
      block.eachChild((node) => {
        branchCommandBlocks(node).forEach(collectBlocks);
        return undefined;
      });
    };
    collectBlocks(this.root);

    for (const block of blocks) {
      const children = branchBlockChildren(block);
      for (let i = 0; i < children.length; i += 1) {
        const node = children[i];
        const startRank = rankOf.get(branchGapKey(block, i));
        const endRank = rankOf.get(branchGapKey(block, i + 1));
        if (
          startRank !== undefined &&
          endRank !== undefined &&
          startRank >= lo &&
          endRank <= hi
        ) {
          this.nodes.push(node);
        }
      }

      block.eachChild((command) => {
        if (!(command instanceof MathCommand)) return undefined;
        const subBlocks = branchCommandBlocks(command);
        if (subBlocks.length === 0) return undefined;
        const first = subBlocks[0];
        const last = subBlocks[subBlocks.length - 1];
        const firstRank = rankOf.get(branchGapKey(first, 0));
        const lastOffset = branchBlockChildren(last).length;
        const lastRank = rankOf.get(branchGapKey(last, lastOffset));
        if (
          firstRank !== undefined &&
          lastRank !== undefined &&
          firstRank >= lo &&
          lastRank <= hi
        ) {
          this.coveredCommands.push(command);
        }
        return undefined;
      });
    }
  }

  /** Add the highlight class to every covered actual math node. */
  highlight() {
    for (const node of this.nodes) {
      const el = node.domFrag().oneElement();
      if (el) domFrag(el).addClass(BRANCH_SELECTED_CLASS);
      this.highlighted.push(node);
    }
    return this;
  }

  /** Remove highlight classes; called before deletion and on teardown. */
  unhighlight() {
    for (const node of this.highlighted) {
      const el = node.domFrag().oneElement();
      if (el) domFrag(el).removeClass(BRANCH_SELECTED_CLASS);
    }
    this.highlighted = [];
    return this;
  }

  /**
   * Delete the range contents structurally and place the cursor at the
   * preserved ANCHOR gap, remapped through the deletion. If the anchor
   * block belonged to a command removed wholesale, the cursor lands in
   * the nearest surviving parent block at that command's former gap.
   */
  deleteIntoCursor(cursor: Cursor) {
    const removal = new Set<MQNode>();
    this.nodes.forEach((node) => removal.add(node));
    this.coveredCommands.forEach((command) => removal.add(command));

    // Only remove maximal subtrees: a whole covered command already
    // carries its partially/fully covered descendants with it.
    const roots: MQNode[] = [];
    removal.forEach((node) => {
      let parent: MQNode | 0 = node.parent;
      let insideRemoval = false;
      while (parent) {
        if (removal.has(parent)) {
          insideRemoval = true;
          break;
        }
        parent = parent.parent;
      }
      if (!insideRemoval) roots.push(node);
    });

    // Choose the landing block/gap for the anchor endpoint BEFORE removal.
    const anchorRoot = roots.find((rootNode) =>
      branchNodeContainsBlock(rootNode, this.anchor.block)
    ) || null;

    let landingBlock: MathBlock;
    let landingIndex: number;
    if (anchorRoot) {
      landingBlock = anchorRoot.parent as MathBlock;
      landingIndex = branchBlockChildren(landingBlock).indexOf(anchorRoot);
    } else {
      landingBlock = this.anchor.block;
      landingIndex = this.anchor.offset;
    }
    const beforeChildren = branchBlockChildren(landingBlock);

    this.unhighlight();
    for (const rootNode of roots) rootNode.remove();

    // Map the old gap index onto the surviving child list.
    const afterChildren = branchBlockChildren(landingBlock);
    let newOffset = 0;
    for (const child of afterChildren) {
      if (beforeChildren.indexOf(child) < landingIndex) newOffset += 1;
    }

    cursor.parent = landingBlock;
    if (newOffset <= 0) {
      cursor[L] = 0;
      cursor[R] = afterChildren[0] || 0;
    } else if (newOffset >= afterChildren.length) {
      cursor[L] = afterChildren[afterChildren.length - 1] || 0;
      cursor[R] = 0;
    } else {
      cursor[L] = afterChildren[newOffset - 1];
      cursor[R] = afterChildren[newOffset];
    }
    cursor.show();
  }
}
