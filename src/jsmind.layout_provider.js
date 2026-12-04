/**
 * @license BSD
 * @copyright 2014-2025 hizzgdev@163.com
 *
 * Project Home:
 *   https://github.com/hizzgdev/jsmind/
 */
import { logger, Direction, EventType } from './jsmind.common.js';

/** Fixed height in pixels of one relation port row below a node. */
export const RELATION_ROW_HEIGHT = 12;

/**
 * Compare two strings by UTF-16 code unit order.
 * @param {string} a
 * @param {string} b
 * @returns {number}
 */
function _code_unit_compare(a, b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

export class LayoutProvider {
    /**
     * Layout engine for positioning nodes and lines.
     * @param {import('./jsmind.js').default} jm - jsMind instance
     * @param {{mode:'full'|'side', hspace:number, vspace:number, pspace:number, cousin_space:number}} options - Layout configuration options
     */
    constructor(jm, options) {
        this.opts = options;
        this.jm = jm;
        this.isside = this.opts.mode == 'side';
        this.bounds = null;

        this.cache_valid = false;

        /** @type {Array<{from:string, to:string, ids:string[]}>} visible relation groups, sorted by (from, to) */
        this.relation_groups = [];
        /** @type {Record<string, Array<{from:string, to:string, ids:string[]}>>} port rows per visible node id */
        this.relation_rows = {};
    }
    /** Initialize layout provider. */
    init() {
        logger.debug('layout.init');
    }
    /** Reset layout state and bounds. */
    reset() {
        logger.debug('layout.reset');
        this.bounds = { n: 0, s: 0, w: 0, e: 0 };
        this.relation_groups = [];
        this.relation_rows = {};
    }
    /**
     * Decide the next child's direction for a parent node.
     * @param {import('./jsmind.node.js').Node} node
     * @returns {number}
     */
    calculate_next_child_direction(node) {
        if (this.isside) {
            return Direction.right;
        }
        var children = node.children || [];
        var children_len = children.length;
        var r = 0;
        for (var i = 0; i < children_len; i++) {
            if (children[i].direction === Direction.left) {
                r--;
            } else {
                r++;
            }
        }
        return children_len > 1 && r > 0 ? Direction.left : Direction.right;
    }
    /** Perform layout and offsets recalculation. */
    layout() {
        logger.debug('layout.layout');
        this._sync_relations();
        this.layout_direction();
        this.layout_offset();
    }
    /**
     * Recompute relation port rows and apply the extra port height to nodes.
     * Must run before any offset calculation, including the partial
     * collapse/expand fast path.
     * @private
     */
    _sync_relations() {
        this._compute_relation_ports();
        this._sync_relation_node_heights();
    }
    /**
     * Group relations by their visible endpoint proxies, in code unit order.
     * @private
     */
    _compute_relation_ports() {
        var groups = [];
        var rows = {};
        this.relation_groups = groups;
        this.relation_rows = rows;
        var mind = this.jm.mind;
        if (!mind || !mind.relations || mind.relations.length === 0) {
            return;
        }
        var group_map = {};
        for (var i = 0; i < mind.relations.length; i++) {
            var relation = mind.relations[i];
            var from_node = this._visible_relation_endpoint(mind.nodes[relation.from]);
            var to_node = this._visible_relation_endpoint(mind.nodes[relation.to]);
            if (!from_node || !to_node || from_node.id === to_node.id) {
                // both endpoints collapse to the same visible node: hidden for now
                continue;
            }
            var key = from_node.id + '' + to_node.id;
            var group = group_map[key];
            if (!group) {
                group = { from: from_node.id, to: to_node.id, ids: [] };
                group_map[key] = group;
                groups.push(group);
            }
            group.ids.push(relation.id);
        }
        groups.sort(function (g1, g2) {
            return (
                _code_unit_compare(g1.from, g2.from) || _code_unit_compare(g1.to, g2.to)
            );
        });
        for (var j = 0; j < groups.length; j++) {
            var g = groups[j];
            g.ids.sort(_code_unit_compare);
            var from_rows = rows[g.from] || (rows[g.from] = []);
            g._from_row = from_rows.length;
            from_rows.push(g);
            var to_rows = rows[g.to] || (rows[g.to] = []);
            g._to_row = to_rows.length;
            to_rows.push(g);
        }
    }
    /**
     * Resolve the visible endpoint of a relation: the node itself when visible,
     * otherwise the first expanded=false ancestor on the path from the root.
     * @private
     * @param {import('./jsmind.node.js').Node} node
     * @returns {import('./jsmind.node.js').Node | null}
     */
    _visible_relation_endpoint(node) {
        if (!node) {
            return null;
        }
        var endpoint = node;
        var current = node.parent;
        while (!!current) {
            if (current.expanded === false) {
                endpoint = current;
            }
            current = current.parent;
        }
        return endpoint;
    }
    /**
     * Apply port row heights to node view data. The theme-measured height is
     * kept as base_height; the effective height is base_height + 12 * rows.
     * Re-measurement (theme change, topic update) is detected and becomes the
     * new base height, so heights never accumulate across refreshes.
     * @private
     */
    _sync_relation_node_heights() {
        var mind = this.jm.mind;
        if (!mind) {
            return;
        }
        var nodes = mind.nodes;
        for (var node_id in nodes) {
            var view_data = nodes[node_id]._data.view;
            if (!view_data) {
                continue;
            }
            var rows = this.relation_rows[node_id];
            var extra = rows ? rows.length * RELATION_ROW_HEIGHT : 0;
            if (view_data._relation_adjusted) {
                if (view_data.height !== view_data._relation_height) {
                    // height was re-measured outside the layout: new base height
                    view_data.base_height = view_data.height;
                }
                view_data.height = view_data.base_height + extra;
                if (extra === 0) {
                    view_data._relation_adjusted = false;
                } else {
                    view_data._relation_height = view_data.height;
                }
            } else if (extra > 0) {
                view_data.base_height = view_data.height;
                view_data.height = view_data.base_height + extra;
                view_data._relation_adjusted = true;
                view_data._relation_height = view_data.height;
            }
        }
    }
    /**
     * Get the theme-measured height of a node, without relation port rows.
     * @private
     * @param {import('./jsmind.node.js').Node} node
     * @returns {number}
     */
    _node_base_height(node) {
        var view_data = node._data.view;
        return view_data._relation_adjusted ? view_data.base_height : view_data.height;
    }
    /**
     * Get the current relation layout: aggregated visible groups with line
     * endpoints in layout coordinates (same coordinate space as
     * get_node_point_in; the view offset is only added at draw time), plus
     * the port rows of every visible node.
     * @returns {{groups: Array<{from:string, to:string, ids:string[], start:{x:number,y:number}, end:{x:number,y:number}}>, nodes: Array<{id:string, baseHeight:number, height:number, rows:Array<{from:string, to:string, ids:string[]}>}>}}
     */
    get_relation_layout() {
        this._compute_relation_ports();
        var mind = this.jm.mind;
        var result = { groups: [], nodes: [] };
        if (!mind) {
            return result;
        }
        for (var i = 0; i < this.relation_groups.length; i++) {
            var g = this.relation_groups[i];
            var from_node = mind.nodes[g.from];
            var to_node = mind.nodes[g.to];
            var point_from = this.get_node_point(from_node);
            var point_to = this.get_node_point(to_node);
            var width_from = from_node._data.view.width;
            var width_to = to_node._data.view.width;
            var center_from = point_from.x + width_from / 2;
            var center_to = point_to.x + width_to / 2;
            result.groups.push({
                from: g.from,
                to: g.to,
                ids: g.ids.slice(),
                start: {
                    x: center_to < center_from ? point_from.x : point_from.x + width_from,
                    y:
                        point_from.y +
                        this._node_base_height(from_node) +
                        RELATION_ROW_HEIGHT * (g._from_row + 0.5),
                },
                end: {
                    x: center_from <= center_to ? point_to.x : point_to.x + width_to,
                    y:
                        point_to.y +
                        this._node_base_height(to_node) +
                        RELATION_ROW_HEIGHT * (g._to_row + 0.5),
                },
            });
        }
        var nodes = mind.nodes;
        for (var node_id in nodes) {
            var node = nodes[node_id];
            if (!this.is_visible(node)) {
                continue;
            }
            var rows = this.relation_rows[node_id] || [];
            result.nodes.push({
                id: node_id,
                baseHeight: this._node_base_height(node),
                height: node._data.view.height,
                rows: rows.map(function (g) {
                    return { from: g.from, to: g.to, ids: g.ids.slice() };
                }),
            });
        }
        result.nodes.sort(function (n1, n2) {
            return _code_unit_compare(n1.id, n2.id);
        });
        return result;
    }
    /** Calculate and set direction for all nodes. */
    layout_direction() {
        this._layout_direction_root();
    }
    /**
     * Set direction layout for root node and its children.
     * @private
     */
    _layout_direction_root() {
        var node = this.jm.mind.root;
        var layout_data = null;
        if ('layout' in node._data) {
            layout_data = node._data.layout;
        } else {
            layout_data = {};
            node._data.layout = layout_data;
        }
        var children = node.children;
        var children_count = children.length;
        layout_data.direction = Direction.center;
        layout_data.side_index = 0;
        if (this.isside) {
            var i = children_count;
            while (i--) {
                this._layout_direction_side(children[i], Direction.right, i);
            }
        } else {
            var i = children_count;
            var subnode = null;
            while (i--) {
                subnode = children[i];
                if (subnode.direction == Direction.left) {
                    this._layout_direction_side(subnode, Direction.left, i);
                } else {
                    this._layout_direction_side(subnode, Direction.right, i);
                }
            }
        }
    }
    /**
     * Set direction layout for a node and its descendants.
     * @private
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @param {number} direction - Direction constant (-1, 0, 1)
     * @param {number} side_index - Index among siblings
     */
    _layout_direction_side(node, direction, side_index) {
        var layout_data = null;
        if ('layout' in node._data) {
            layout_data = node._data.layout;
        } else {
            layout_data = {};
            node._data.layout = layout_data;
        }
        var children = node.children;
        var children_count = children.length;

        layout_data.direction = direction;
        layout_data.side_index = side_index;
        var i = children_count;
        while (i--) {
            this._layout_direction_side(children[i], direction, i);
        }
    }
    /** Calculate and set position offsets for all nodes. */
    layout_offset() {
        var node = this.jm.mind.root;
        var layout_data = node._data.layout;
        layout_data.offset_x = 0;
        layout_data.offset_y = 0;
        layout_data.outer_height = 0;
        var children = node.children;
        var i = children.length;
        var left_nodes = [];
        var right_nodes = [];
        var subnode = null;
        while (i--) {
            subnode = children[i];
            if (subnode._data.layout.direction == Direction.right) {
                right_nodes.unshift(subnode);
            } else {
                left_nodes.unshift(subnode);
            }
        }
        layout_data.left_nodes = left_nodes;
        layout_data.right_nodes = right_nodes;
        layout_data.outer_height_left = this._layout_offset_subnodes(left_nodes);
        layout_data.outer_height_right = this._layout_offset_subnodes(right_nodes);
        this.bounds.e = node._data.view.width / 2;
        this.bounds.w = 0 - this.bounds.e;
        this.bounds.n = 0;
        this.bounds.s = Math.max(layout_data.outer_height_left, layout_data.outer_height_right);
    }
    /**
     * Layout both the x and y axis for subnodes.
     * @private
     * @param {import('./jsmind.node.js').Node[]} nodes - Array of nodes to layout
     * @returns {number} Total height of all nodes
     */
    _layout_offset_subnodes(nodes) {
        var total_height = 0;
        var nodes_count = nodes.length;
        var i = nodes_count;
        var node = null;
        var node_outer_height = 0;
        var layout_data = null;
        var base_y = 0;
        var pd = null; // parent._data
        while (i--) {
            node = nodes[i];
            layout_data = node._data.layout;
            if (pd == null) {
                pd = node.parent._data;
            }

            node_outer_height = this._layout_offset_subnodes(node.children);
            if (!node.expanded) {
                node_outer_height = 0;
                this.set_visible(node.children, false);
            }
            node_outer_height = Math.max(node._data.view.height, node_outer_height);

            if (this._should_reserve_cousin_space(node)) {
                node_outer_height += this.opts.cousin_space;
            }

            layout_data.outer_height = node_outer_height;
            layout_data.offset_y = base_y - node_outer_height / 2;
            layout_data.offset_x =
                this.opts.hspace * layout_data.direction +
                (pd.view.width * (pd.layout.direction + layout_data.direction)) / 2;
            if (!node.parent.isroot) {
                layout_data.offset_x += this.opts.pspace * layout_data.direction;
            }

            base_y = base_y - node_outer_height - this.opts.vspace;
            total_height += node_outer_height;
        }
        if (nodes_count > 1) {
            total_height += this.opts.vspace * (nodes_count - 1);
        }
        i = nodes_count;
        var middle_height = total_height / 2;
        while (i--) {
            node = nodes[i];
            node._data.layout.offset_y += middle_height;
        }
        return total_height;
    }
    /**
     * Layout the y axis only, for collapse/expand a node.
     * @private
     * @param {import('./jsmind.node.js').Node[]} nodes - Array of nodes to layout
     * @returns {number} Total height of all nodes
     */
    _layout_offset_subnodes_height(nodes) {
        var total_height = 0;
        var nodes_count = nodes.length;
        var i = nodes_count;
        var node = null;
        var node_outer_height = 0;
        var layout_data = null;
        var base_y = 0;
        var pd = null; // parent._data
        while (i--) {
            node = nodes[i];
            layout_data = node._data.layout;
            if (pd == null) {
                pd = node.parent._data;
            }

            node_outer_height = this._layout_offset_subnodes_height(node.children);
            if (!node.expanded) {
                node_outer_height = 0;
            }
            node_outer_height = Math.max(node._data.view.height, node_outer_height);
            if (this._should_reserve_cousin_space(node)) {
                node_outer_height += this.opts.cousin_space;
            }

            layout_data.outer_height = node_outer_height;
            layout_data.offset_y = base_y - node_outer_height / 2;
            base_y = base_y - node_outer_height - this.opts.vspace;
            total_height += node_outer_height;
        }
        if (nodes_count > 1) {
            total_height += this.opts.vspace * (nodes_count - 1);
        }
        i = nodes_count;
        var middle_height = total_height / 2;
        while (i--) {
            node = nodes[i];
            node._data.layout.offset_y += middle_height;
        }
        return total_height;
    }
    /**
     * Check if node should reserve cousin space.
     * @private
     * @param {import('./jsmind.node.js').Node} node - Node to check
     * @returns {boolean} True if cousin space should be reserved
     */
    _should_reserve_cousin_space(node) {
        return node.children.length > 0 && node.parent.children.length > 1;
    }
    /**
     * Get absolute offset for a node.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {{x:number, y:number}} Absolute position offset
     */
    get_node_offset(node) {
        var layout_data = node._data.layout;
        var offset_cache = null;
        if ('_offset_' in layout_data && this.cache_valid) {
            offset_cache = layout_data._offset_;
        } else {
            offset_cache = { x: -1, y: -1 };
            layout_data._offset_ = offset_cache;
        }
        if (offset_cache.x == -1 || offset_cache.y == -1) {
            var x = layout_data.offset_x;
            var y = layout_data.offset_y;
            if (!node.isroot) {
                var offset_p = this.get_node_offset(node.parent);
                x += offset_p.x;
                y += offset_p.y;
            }
            offset_cache.x = x;
            offset_cache.y = y;
        }
        return offset_cache;
    }
    /**
     * Get anchor point for lines on a node.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {{x:number, y:number}} Anchor point coordinates
     */
    get_node_point(node) {
        var view_data = node._data.view;
        var offset_p = this.get_node_offset(node);
        var p = {};
        p.x = offset_p.x + (view_data.width * (node._data.layout.direction - 1)) / 2;
        p.y = offset_p.y - view_data.height / 2;
        return p;
    }
    /**
     * Get input point for lines on a node.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {{x:number, y:number}} Input point coordinates
     */
    get_node_point_in(node) {
        var p = this.get_node_offset(node);
        return p;
    }
    /**
     * Get output point for lines on a node.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {{x:number, y:number}} Output point coordinates
     */
    get_node_point_out(node) {
        var layout_data = node._data.layout;
        var pout_cache = null;
        if ('_pout_' in layout_data && this.cache_valid) {
            pout_cache = layout_data._pout_;
        } else {
            pout_cache = { x: -1, y: -1 };
            layout_data._pout_ = pout_cache;
        }
        if (pout_cache.x == -1 || pout_cache.y == -1) {
            if (node.isroot) {
                pout_cache.x = 0;
                pout_cache.y = 0;
            } else {
                var view_data = node._data.view;
                var offset_p = this.get_node_offset(node);
                pout_cache.x =
                    offset_p.x + (view_data.width + this.opts.pspace) * node._data.layout.direction;
                pout_cache.y = offset_p.y;
            }
        }
        return pout_cache;
    }
    /**
     * Get expander point for a node.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {{x:number, y:number}} Expander point coordinates
     */
    get_expander_point(node) {
        var p = this.get_node_point_out(node);
        var ex_p = {};
        if (node._data.layout.direction == Direction.right) {
            ex_p.x = p.x - this.opts.pspace;
        } else {
            ex_p.x = p.x;
        }
        ex_p.y = p.y - Math.ceil(this.opts.pspace / 2);
        return ex_p;
    }
    /**
     * Get minimal canvas size to contain all nodes.
     * @returns {{w:number, h:number}} Minimum size required
     */
    get_min_size() {
        var nodes = this.jm.mind.nodes;
        var node = null;
        var pout = null;
        for (var node_id in nodes) {
            node = nodes[node_id];
            pout = this.get_node_point_out(node);
            if (pout.x > this.bounds.e) {
                this.bounds.e = pout.x;
            }
            if (pout.x < this.bounds.w) {
                this.bounds.w = pout.x;
            }
        }
        return {
            w: this.bounds.e - this.bounds.w,
            h: this.bounds.s - this.bounds.n,
        };
    }
    /**
     * Toggle node expanded/collapsed state.
     * @param {import('./jsmind.node.js').Node} node - Target node
     */
    toggle_node(node) {
        if (node.isroot) {
            return;
        }
        if (node.expanded) {
            this.collapse_node(node);
        } else {
            this.expand_node(node);
        }
    }
    /**
     * Expand a node and show its children.
     * @param {import('./jsmind.node.js').Node} node - Target node
     */
    expand_node(node) {
        node.expanded = true;
        this.part_layout(node);
        this.set_visible(node.children, true);
        this.jm.invoke_event_handle(EventType.show, {
            evt: 'expand_node',
            data: [],
            node: node.id,
        });
    }
    /**
     * Collapse a node and hide its children.
     * @param {import('./jsmind.node.js').Node} node - Target node
     */
    collapse_node(node) {
        node.expanded = false;
        this.part_layout(node);
        this.set_visible(node.children, false);
        this.jm.invoke_event_handle(EventType.show, {
            evt: 'collapse_node',
            data: [],
            node: node.id,
        });
    }
    /** Expand all nodes in the mind map. */
    expand_all() {
        var nodes = this.jm.mind.nodes;
        var c = 0;
        var node;
        for (var node_id in nodes) {
            node = nodes[node_id];
            if (!node.expanded) {
                node.expanded = true;
                c++;
            }
        }
        if (c > 0) {
            var root = this.jm.mind.root;
            this.part_layout(root);
            this.set_visible(root.children, true);
        }
    }
    /** Collapse all nodes in the mind map. */
    collapse_all() {
        var nodes = this.jm.mind.nodes;
        var c = 0;
        var node;
        for (var node_id in nodes) {
            node = nodes[node_id];
            if (node.expanded && !node.isroot) {
                node.expanded = false;
                c++;
            }
        }
        if (c > 0) {
            var root = this.jm.mind.root;
            this.part_layout(root);
            this.set_visible(root.children, true);
        }
    }
    /**
     * Expand nodes to a specific depth level.
     * @param {number} target_depth - Target depth level
     * @param {import('./jsmind.node.js').Node[]=} curr_nodes - Current nodes to process
     * @param {number=} curr_depth - Current depth level
     */
    expand_to_depth(target_depth, curr_nodes, curr_depth) {
        if (target_depth < 1) {
            return;
        }
        var nodes = curr_nodes || this.jm.mind.root.children;
        var depth = curr_depth || 1;
        var i = nodes.length;
        var node = null;
        while (i--) {
            node = nodes[i];
            if (depth < target_depth) {
                if (!node.expanded) {
                    this.expand_node(node);
                }
                this.expand_to_depth(target_depth, node.children, depth + 1);
            }
            if (depth == target_depth) {
                if (node.expanded) {
                    this.collapse_node(node);
                }
            }
        }
    }
    /**
     * Perform partial layout for a node and its subtree.
     * @param {import('./jsmind.node.js').Node} node - Target node
     */
    part_layout(node) {
        var root = this.jm.mind.root;
        if (!!root) {
            this._sync_relations();
            var root_layout_data = root._data.layout;
            if (node.isroot) {
                root_layout_data.outer_height_right = this._layout_offset_subnodes_height(
                    root_layout_data.right_nodes
                );
                root_layout_data.outer_height_left = this._layout_offset_subnodes_height(
                    root_layout_data.left_nodes
                );
            } else {
                if (node._data.layout.direction == Direction.right) {
                    root_layout_data.outer_height_right = this._layout_offset_subnodes_height(
                        root_layout_data.right_nodes
                    );
                } else {
                    root_layout_data.outer_height_left = this._layout_offset_subnodes_height(
                        root_layout_data.left_nodes
                    );
                }
            }
            this.bounds.s = Math.max(
                root_layout_data.outer_height_left,
                root_layout_data.outer_height_right
            );
            this.cache_valid = false;
        } else {
            logger.warn('can not found root node');
        }
    }
    /**
     * Set visibility for nodes and their children.
     * @param {import('./jsmind.node.js').Node[]} nodes - Array of nodes
     * @param {boolean} visible - Visibility state
     */
    set_visible(nodes, visible) {
        var i = nodes.length;
        var node = null;
        var layout_data = null;
        while (i--) {
            node = nodes[i];
            layout_data = node._data.layout;
            if (node.expanded) {
                this.set_visible(node.children, visible);
            } else {
                this.set_visible(node.children, false);
            }
            if (!node.isroot) {
                node._data.layout.visible = visible;
            }
        }
    }
    /**
     * Check if a node is expanded.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {boolean} True if node is expanded
     */
    is_expand(node) {
        return node.expanded;
    }
    /**
     * Check if a node is visible.
     * @param {import('./jsmind.node.js').Node} node - Target node
     * @returns {boolean} True if node is visible
     */
    is_visible(node) {
        var layout_data = node._data.layout;
        if ('visible' in layout_data && !layout_data.visible) {
            return false;
        } else {
            return true;
        }
    }
}
