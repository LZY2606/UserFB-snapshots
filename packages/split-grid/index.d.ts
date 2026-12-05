export interface ConstraintRange {
    start: number
    end: number
    min?: number
    max?: number
}

export interface ConstraintParent {
    grid: HTMLElement
    start: number
    end: number
}

export interface ConstraintRecord {
    grid: HTMLElement
    gutters: number[]
    constraints: ConstraintRange[]
    parent?: ConstraintParent
}

export interface ConstraintGroupStyle {
    element: HTMLElement
    style: string
}

export interface ConstraintDragSession {
    readonly record: unknown
    readonly track: number
    readonly baseline: number[]
    readonly pointerStart: number
    readonly leftBoundaryStart: number
    lastStyle?: string
}

export interface ConstraintGroup {
    startDrag(
        grid: HTMLElement,
        gutterTrack: number,
        pointerPosition: number,
    ): ConstraintDragSession | null
    dragTo(
        session: ConstraintDragSession,
        pointerPosition: number,
        writeStyle?: (
            grid: HTMLElement,
            property: string,
            style: string,
        ) => void,
    ): {styles: ConstraintGroupStyle[]; activeStyle: string}
    endDrag(session: ConstraintDragSession): void
    destroy(): void
    destroyed(): boolean
    handles(grid: HTMLElement, track: number): boolean
    readonly gridElements: HTMLElement[]
}

export function createConstraintGroup(
    records: ConstraintRecord[],
): ConstraintGroup

export interface ColumnGutterOptions {
    element?: HTMLElement
    track: number
    constraintGroup?: ConstraintGroup | null
}

export interface RowGutterOptions {
    element?: HTMLElement
    track: number
}

export interface Options {
    columnGutters?: ColumnGutterOptions[]
    rowGutters?: RowGutterOptions[]
    constraintGroup?: ConstraintGroup | null
    columnMinSizes?: Record<number, number>
    rowMinSizes?: Record<number, number>
    columnMaxSizes?: Record<number, number>
    rowMaxSizes?: Record<number, number>
    minSize?: number
    maxSize?: number
    columnMinSize?: number
    rowMinSize?: number
    columnMaxSize?: number
    rowMaxSize?: number
    snapOffset?: number
    columnSnapOffset?: number
    rowSnapOffset?: number
    dragInterval?: number
    columnDragInterval?: number
    rowDragInterval?: number
    cursor?: string
    columnCursor?: string
    rowCursor?: string
    onDrag?: (direction: 'row' | 'column', track: number, style: string) => void
    onDragStart?: (direction: 'row' | 'column', track: number) => void
    onDragEnd?: (direction: 'row' | 'column', track: number) => void
    writeStyle?: (
        grid: HTMLElement,
        property: string,
        style: string,
    ) => void
    gridTemplateColumns?: string
    gridTemplateRows?: string
}

export interface SplitGridInstance {
    addColumnGutter(
        element: HTMLElement,
        track: number,
        options?: Partial<ColumnGutterOptions>,
    ): void
    addRowGutter(element: HTMLElement, track: number): void
    removeColumnGutter(track: number, immediate?: boolean): void
    removeRowGutter(track: number, immediate?: boolean): void
    destroy(immediate?: boolean): void
}

export default function Split(options: Options): SplitGridInstance
