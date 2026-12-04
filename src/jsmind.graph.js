/**
 * @license BSD
 * @copyright 2014-2025 hizzgdev@163.com
 *
 * Project Home:
 *   https://github.com/hizzgdev/jsmind/
 */

import { $ } from './jsmind.dom.js';
import { logger } from './jsmind.common.js';

/** Color of relation lines between branches. */
const RELATION_LINE_COLOR = '#8b5cf6';
/** Width of relation lines in pixels. */
const RELATION_LINE_WIDTH = 2;
/** Length of the relation line arrow head in pixels. */
const RELATION_ARROW_SIZE = 9;

/**
 * SVG-based graph renderer.
 */
class SvgGraph {
    /**
     * Create SVG graph renderer.
     * @param {import('./jsmind.view_provider.js').ViewProvider} view - View provider instance
     */
    constructor(view) {
        this.view = view;
        this.opts = view.opts;
        this.e_svg = SvgGraph.c('svg');
        this.e_svg.setAttribute('class', 'jsmind');
        this.size = { w: 0, h: 0 };
        /** @type {SVGPathElement[]} */
        this.lines = [];
        this.line_drawing = {
            straight: this._line_to,
            curved: this._bezier_to,
        };
        this.init_line_render();
        this._init_relation_arrow_marker();
    }
    /** Define the arrow head marker used by relation lines. */
    _init_relation_arrow_marker() {
        var defs = SvgGraph.c('defs');
        var marker = SvgGraph.c('marker');
        marker.setAttribute('id', 'jsmind-relation-arrow');
        marker.setAttribute('viewBox', '0 0 10 10');
        marker.setAttribute('refX', '9');
        marker.setAttribute('refY', '5');
        marker.setAttribute('markerWidth', '7');
        marker.setAttribute('markerHeight', '7');
        marker.setAttribute('orient', 'auto-start-reverse');
        var arrow = SvgGraph.c('path');
        arrow.setAttribute('d', 'M 0 0 L 10 5 L 0 10 z');
        arrow.setAttribute('fill', RELATION_LINE_COLOR);
        marker.appendChild(arrow);
        defs.appendChild(marker);
        this.e_svg.appendChild(defs);
    }
    /** @param {string} tag */
    static c(tag) {
        return $.d.createElementNS('http://www.w3.org/2000/svg', tag);
    }
    /** Choose line drawing renderer. */
    init_line_render() {
        if (typeof this.opts.custom_line_render === 'function') {
            /** @type {(path:SVGPathElement,x1:number,y1:number,x2:number,y2:number)=>void} */
            this.drawing = (path, x1, y1, x2, y2) => {
                try {
                    this.opts.custom_line_render.call(this, {
                        ctx: path,
                        start_point: { x: x1, y: y1 },
                        end_point: { x: x2, y: y2 },
                    });
                } catch (e) {
                    logger.error('custom line renderer error: ', e);
                }
            };
        } else {
            /** @type {(path:SVGPathElement,x1:number,y1:number,x2:number,y2:number)=>void} */
            this.drawing = this.line_drawing[this.opts.line_style] || this.line_drawing.curved;
        }
    }
    /** @returns {SVGSVGElement} */
    element() {
        return this.e_svg;
    }
    /** @param {number} w @param {number} h */
    set_size(w, h) {
        this.size.w = w;
        this.size.h = h;
        this.e_svg.setAttribute('width', w);
        this.e_svg.setAttribute('height', h);
    }
    clear() {
        var len = this.lines.length;
        while (len--) {
            this.e_svg.removeChild(this.lines[len]);
        }
        this.lines.length = 0;
    }
    /** @param {{x:number,y:number}} pout @param {{x:number,y:number}} pin @param {{x:number,y:number}} offset @param {string=} color */
    draw_line(pout, pin, offset, color) {
        var line = SvgGraph.c('path');
        line.setAttribute('stroke', color || this.opts.line_color);
        line.setAttribute('stroke-width', this.opts.line_width);
        line.setAttribute('fill', 'transparent');
        this.lines.push(line);
        this.e_svg.appendChild(line);
        this.drawing(
            line,
            pin.x + offset.x,
            pin.y + offset.y,
            pout.x + offset.x,
            pout.y + offset.y
        );
    }
    /**
     * Draw a directed relation line with an arrow head at the end point.
     * @param {{x:number,y:number}} start - Start point in layout coordinates
     * @param {{x:number,y:number}} end - End point in layout coordinates
     * @param {{x:number,y:number}} offset - View offset, applied here only
     */
    draw_relation_line(start, end, offset) {
        var line = SvgGraph.c('path');
        line.setAttribute('stroke', RELATION_LINE_COLOR);
        line.setAttribute('stroke-width', RELATION_LINE_WIDTH);
        line.setAttribute('fill', 'transparent');
        line.setAttribute('marker-end', 'url(#jsmind-relation-arrow)');
        line.setAttribute('pointer-events', 'none');
        this.lines.push(line);
        this.e_svg.appendChild(line);
        this.drawing(
            line,
            start.x + offset.x,
            start.y + offset.y,
            end.x + offset.x,
            end.y + offset.y
        );
    }

    /** @param {CanvasRenderingContext2D} dest_canvas_ctx @param {(()=>void)=} callback */
    copy_to(dest_canvas_ctx, callback) {
        var img = new Image();
        img.onload = function () {
            dest_canvas_ctx.drawImage(img, 0, 0);
            !!callback && callback();
        };
        img.src =
            'data:image/svg+xml;base64,' + btoa(new XMLSerializer().serializeToString(this.e_svg));
    }
    /**
     * Draw bezier curve to SVG path.
     * @internal
     * @param {SVGPathElement} path - SVG path element
     * @param {number} x1 - Start x coordinate
     * @param {number} y1 - Start y coordinate
     * @param {number} x2 - End x coordinate
     * @param {number} y2 - End y coordinate
     */
    _bezier_to(path, x1, y1, x2, y2) {
        path.setAttribute(
            'd',
            'M ' +
                x1 +
                ' ' +
                y1 +
                ' C ' +
                (x1 + ((x2 - x1) * 2) / 3) +
                ' ' +
                y1 +
                ', ' +
                x1 +
                ' ' +
                y2 +
                ', ' +
                x2 +
                ' ' +
                y2
        );
    }
    /**
     * Draw straight line to SVG path.
     * @internal
     * @param {SVGPathElement} path - SVG path element
     * @param {number} x1 - Start x coordinate
     * @param {number} y1 - Start y coordinate
     * @param {number} x2 - End x coordinate
     * @param {number} y2 - End y coordinate
     */
    _line_to(path, x1, y1, x2, y2) {
        path.setAttribute('d', 'M ' + x1 + ' ' + y1 + ' L ' + x2 + ' ' + y2);
    }
}

/**
 * Canvas-based graph renderer.
 */
class CanvasGraph {
    /**
     * Create canvas graph renderer.
     * @param {import('./jsmind.view_provider.js').ViewProvider} view - View provider instance
     */
    constructor(view) {
        this.opts = view.opts;
        this.e_canvas = $.c('canvas');
        this.e_canvas.className = 'jsmind';
        this.canvas_ctx = /** @type {CanvasRenderingContext2D} */ (this.e_canvas.getContext('2d'));
        this.size = { w: 0, h: 0 };
        this.line_drawing = {
            straight: this._line_to,
            curved: this._bezier_to,
        };
        this.dpr = view.device_pixel_ratio;
        this.init_line_render();
    }
    /** Choose line drawing renderer. */
    init_line_render() {
        if (typeof this.opts.custom_line_render === 'function') {
            /** @type {(ctx:CanvasRenderingContext2D,x1:number,y1:number,x2:number,y2:number)=>void} */
            this.drawing = (ctx, x1, y1, x2, y2) => {
                try {
                    this.opts.custom_line_render.call(this, {
                        ctx,
                        start_point: { x: x1, y: y1 },
                        end_point: { x: x2, y: y2 },
                    });
                } catch (e) {
                    logger.error('custom line render error: ', e);
                }
            };
        } else {
            /** @type {(ctx:CanvasRenderingContext2D,x1:number,y1:number,x2:number,y2:number)=>void} */
            this.drawing = this.line_drawing[this.opts.line_style] || this.line_drawing.curved;
        }
    }
    /** @returns {HTMLCanvasElement} */
    element() {
        return this.e_canvas;
    }
    /** @param {number} w @param {number} h */
    set_size(w, h) {
        this.size.w = w;
        this.size.h = h;
        if (this.e_canvas.width && this.e_canvas.height && this.canvas_ctx.scale) {
            this.e_canvas.width = w * this.dpr;
            this.e_canvas.height = h * this.dpr;

            this.e_canvas.style.width = w + 'px';
            this.e_canvas.style.height = h + 'px';
            this.canvas_ctx.scale(this.dpr, this.dpr);
        } else {
            this.e_canvas.width = w;
            this.e_canvas.height = h;
        }
    }

    /** Clear the canvas. */
    clear() {
        this.canvas_ctx.clearRect(0, 0, this.size.w, this.size.h);
    }
    /** @param {{x:number,y:number}} pout @param {{x:number,y:number}} pin @param {{x:number,y:number}} offset @param {string=} color */
    draw_line(pout, pin, offset, color) {
        var ctx = this.canvas_ctx;
        ctx.strokeStyle = color || this.opts.line_color;
        ctx.lineWidth = this.opts.line_width;
        ctx.lineCap = 'round';
        this.drawing(ctx, pin.x + offset.x, pin.y + offset.y, pout.x + offset.x, pout.y + offset.y);
    }
    /**
     * Draw a directed relation line with an arrow head at the end point.
     * @param {{x:number,y:number}} start - Start point in layout coordinates
     * @param {{x:number,y:number}} end - End point in layout coordinates
     * @param {{x:number,y:number}} offset - View offset, applied here only
     */
    draw_relation_line(start, end, offset) {
        var ctx = this.canvas_ctx;
        var x1 = start.x + offset.x;
        var y1 = start.y + offset.y;
        var x2 = end.x + offset.x;
        var y2 = end.y + offset.y;
        ctx.strokeStyle = RELATION_LINE_COLOR;
        ctx.fillStyle = RELATION_LINE_COLOR;
        ctx.lineWidth = RELATION_LINE_WIDTH;
        ctx.lineCap = 'round';
        this.drawing(ctx, x1, y1, x2, y2);
        var angle = Math.atan2(y2 - y1, x2 - x1);
        var spread = Math.PI / 7;
        ctx.beginPath();
        ctx.moveTo(x2, y2);
        ctx.lineTo(
            x2 - RELATION_ARROW_SIZE * Math.cos(angle - spread),
            y2 - RELATION_ARROW_SIZE * Math.sin(angle - spread)
        );
        ctx.lineTo(
            x2 - RELATION_ARROW_SIZE * Math.cos(angle + spread),
            y2 - RELATION_ARROW_SIZE * Math.sin(angle + spread)
        );
        ctx.closePath();
        ctx.fill();
    }
    /** @param {CanvasRenderingContext2D} dest_canvas_ctx @param {(()=>void)=} callback */
    copy_to(dest_canvas_ctx, callback) {
        dest_canvas_ctx.drawImage(this.e_canvas, 0, 0, this.size.w, this.size.h);
        !!callback && callback();
    }
    /**
     * Draw bezier curve on canvas.
     * @internal
     * @param {CanvasRenderingContext2D} ctx - Canvas context
     * @param {number} x1 - Start x coordinate
     * @param {number} y1 - Start y coordinate
     * @param {number} x2 - End x coordinate
     * @param {number} y2 - End y coordinate
     */
    _bezier_to(ctx, x1, y1, x2, y2) {
        ctx.beginPath();
        ctx.moveTo(x1, y1);
        ctx.bezierCurveTo(x1 + ((x2 - x1) * 2) / 3, y1, x1, y2, x2, y2);
        ctx.stroke();
    }
    /**
     * Draw straight line on canvas.
     * @internal
     * @param {CanvasRenderingContext2D} ctx - Canvas context
     * @param {number} x1 - Start x coordinate
     * @param {number} y1 - Start y coordinate
     * @param {number} x2 - End x coordinate
     * @param {number} y2 - End y coordinate
     */
    _line_to(ctx, x1, y1, x2, y2) {
        ctx.beginPath();
        ctx.moveTo(x1, y1);
        ctx.lineTo(x2, y2);
        ctx.stroke();
    }
}

/**
 * Initialize graph renderer based on engine type.
 * @param {import('./jsmind.view_provider.js').ViewProvider} view - View provider instance
 * @param {'canvas'|'svg'} engine - Rendering engine type
 * @returns {SvgGraph|CanvasGraph} Graph renderer instance
 */
export function init_graph(view, engine) {
    return engine.toLowerCase() === 'svg' ? new SvgGraph(view) : new CanvasGraph(view);
}
