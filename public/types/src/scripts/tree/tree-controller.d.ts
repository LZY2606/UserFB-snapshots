import type Choices from '../choices';
import { TreeModel } from './tree-model';
/**
 * Renders the {@link TreeModel} inside the existing Choices dropdown list and
 * translates tree gestures (pointer, keyboard, search) into the existing store
 * item actions. The tree never stores its own selection: every toggle calls
 * `Choices._addItem` / `Choices._removeItem` on the linked leaf ChoiceFull, so
 * the store, emitted events and the backing `<select>` stay in sync through the
 * standard pipeline.
 */
export declare class TreeController {
    private readonly choices;
    private readonly model;
    private readonly listEl;
    private highlightedNodeId;
    constructor(choices: Choices, model: TreeModel);
    get treeModel(): TreeModel;
    /** Full reconciliation of rows for the current expansion/search state. */
    render(): void;
    /** Re-applies the keyboard cursor after the dropdown is (re)opened. */
    onDropdownShown(): void;
    expandAll(): void;
    collapseAll(): void;
    /** Handles the shared search input; tree filtering is presentation-only. */
    handleSearchInput(value: string): void;
    /** Restores the initial leaf selection after a native form reset. */
    handleFormReset(): void;
    /** Pointer activation routed from Choices' capture mousedown listener. */
    handlePointerDown(rowEl: HTMLElement, event: MouseEvent): void;
    /** Mouse hover routing from Choices' mouseover listener. */
    highlightRow(rowEl: HTMLElement): void;
    /** Keyboard routing from Choices' keydown listener. */
    handleKeyDown(event: KeyboardEvent): void;
    private activateNode;
    private toggleLeaf;
    private toggleBranch;
    private availableSlots;
    private moveHighlight;
    private handleRight;
    private handleLeft;
    private setHighlight;
    private applyHighlight;
    private clearHighlight;
    private syncBackingOptions;
    private createNotice;
    private ensureRow;
    private updateRow;
}
