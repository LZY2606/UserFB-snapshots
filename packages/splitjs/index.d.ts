// Type definitions for Split.js
// Project: https://github.com/nathancahill/split/tree/master/packages/splitjs
// Definitions by: Ilia Choly <https://github.com/icholy>
// Definitions: https://github.com/DefinitelyTyped/DefinitelyTyped
// TypeScript Version: 2.1

// Global variable outside module loader
export as namespace Split

// Module loader
export = Split

declare function Split(
    elements: Array<string | HTMLElement>,
    options?: Split.Options,
): Split.Instance

declare namespace Split {
    type Partial<T> = { [P in keyof T]?: T[P] }
    type CSSStyleDeclarationPartial = Partial<CSSStyleDeclaration>

    interface Options {
        // Initial sizes of each element in percents or CSS values.
        sizes?: number[]

        // Minimum size of each element. Values may be functions returning
        // numbers, which are evaluated every time the constraint layout
        // runs. Use this to feed a nested split's getTotalMinSize() into
        // the outer split.
        minSize?: number | Array<number | (() => number)>

        // Maximum size of each element.
        maxSize?: number | number[]

        expandToMin?: boolean

        // Gutter size in pixels.
        gutterSize?: number

        gutterAlign?: string

        // Snap to minimum size offset in pixels.
        snapOffset?: number | number[]

        dragInterval?: number

        // Direction to split: horizontal or vertical.
        direction?: 'horizontal' | 'vertical'

        // Cursor to display while dragging.
        cursor?: string

        // Stable pane ids used by saveLayout/restoreLayout and
        // collapsePriority. Defaults to the element ids.
        paneIds?: string[]

        // Which panes may be collapsed automatically when the container is
        // too small to fit every minimum size.
        collapsible?: boolean | boolean[]

        // Pane ids in the order they should be auto-collapsed when space
        // runs out. Ids listed first are collapsed first.
        collapsePriority?: string[]

        // Callback on drag.
        onDrag?(sizes: number[]): void

        // Callback on drag start.
        onDragStart?(sizes: number[]): void

        // Callback on drag end.
        onDragEnd?(sizes: number[]): void

        // Called to create each gutter element
        gutter?(
            index: number,
            direction: 'horizontal' | 'vertical',
        ): HTMLElement

        // Called to set the style of each element.
        elementStyle?(
            dimension: 'width' | 'height',
            elementSize: number,
            gutterSize: number,
            index: number,
        ): CSSStyleDeclarationPartial

        // Called to set the style of the gutter.
        gutterStyle?(
            dimension: 'width' | 'height',
            gutterSize: number,
            index: number,
        ): CSSStyleDeclarationPartial
    }

    interface LayoutPane {
        // Stable pane id.
        id: string

        // Current size in percent (0 when collapsed).
        size: number

        // Whether the pane is collapsed.
        collapsed: boolean

        // Whether the pane was collapsed automatically due to a space
        // shortage (as opposed to collapsed by the user).
        autoCollapsed: boolean

        // The ratio the pane had before it was collapsed.
        expandedSize: number
    }

    interface Layout {
        panes: LayoutPane[]
    }

    interface Instance {
        // setSizes behaves the same as the sizes configuration option, passing an array of percents or CSS values.
        // It updates the sizes of the elements in the split.
        setSizes(sizes: number[]): void

        // getSizes returns an array of percents, suitable for using with setSizes or creation.
        getSizes(): number[]

        // collapse changes the size of element at index to 0.
        // Every element except the last is collapsed towards the front (left or top).
        // The last is collapsed towards the back.
        collapse(index: number): void

        // expand restores a collapsed element to the size it had before
        // collapsing. The other elements give up space proportionally.
        expand(index: number): void

        // saveLayout serializes the current layout keyed by stable pane id,
        // including the pre-collapse ratios of collapsed panes.
        saveLayout(): Layout

        // restoreLayout restores a layout saved with saveLayout. Panes are
        // matched by pane id; panes missing from the snapshot keep their
        // current size and snapshot entries without a matching pane are
        // dropped, preserving the relative ratios of the surviving panes.
        restoreLayout(layout: Layout): void

        // relayout re-evaluates the constraint layout against the current
        // container size: auto-collapsing collapsible panes when the
        // minimum sizes no longer fit, restoring space-collapsed panes when
        // they fit again, and redistributing the space across the visible
        // panes. Call it when the container is resized without a window
        // resize event (e.g. nested splits).
        relayout(): void

        // getMinSizes returns the current effective minimum size of each
        // element in pixels.
        getMinSizes(): number[]

        // getTotalMinSize returns the total minimum size of the split in
        // pixels, including gutters. Feed it into an outer split's minSize
        // as a function so inner minimums participate in the outer
        // allocation.
        getTotalMinSize(): number

        // Destroy the instance. It removes the gutter elements, and the size CSS styles Split.js set.
        destroy(preserveStyles?: boolean, preserveGutters?: boolean): void
    }
}
