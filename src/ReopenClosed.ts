/**
 * Closed-tab history snapshots and reopen placement against the current layout.
 *
 * The history only stores serializable tab references and structural anchors.
 * Closing still unmounts tab content immediately; a reopened tab is loaded as a
 * fresh {@link TabData} by the application and placed into the user's current
 * layout instead of replaying an old layout snapshot.
 * @module
 */
import {
  BoxData,
  DockMode,
  LayoutData,
  PanelData,
  TabBase,
  TabData,
  TabGroup,
} from "./DockData";
import * as Algorithm from "./Algorithm";

/** Outcome of {@link DockLayout.reopenClosedTab}. */
export type ReopenResult = 'restored' | 'unavailable' | 'stale' | 'empty';

/** A dockbox subtree that was adjacent to a closed tab. */
export interface ClosedSubtreeRef {
  id: string;
  isBox: boolean;
  mode?: DockMode;
}

/** Adjacent subtrees on one ancestor level of a closed tab, nearest level first. */
export interface ClosedAnchorLevel {
  boxId: string;
  mode: DockMode;
  /** Subtree that followed the closed tab's own subtree in this box. */
  right?: ClosedSubtreeRef;
  /** Subtree that preceded the closed tab's own subtree in this box. */
  left?: ClosedSubtreeRef;
}

/**
 * Serializable record of a closed tab. It never holds tab content and is not
 * part of the saved layout format.
 */
export interface ClosedTabRecord {
  /** Reference produced by `saveTab` (or `{id}` without a custom saver). */
  tab: TabBase;
  group?: string;
  /** Id of the panel that contained the tab. */
  panelId: string;
  /** Id of the tab directly to the left inside the original panel. */
  leftId?: string;
  /** Id of the tab directly to the right inside the original panel. */
  rightId?: string;
  /** Layer that held the original panel (`horizontal`/`vertical` means dockbox). */
  layer: DockMode;
  /** Ancestor boxes from the panel parent up to the layer root. */
  levels: ClosedAnchorLevel[];
}

const DOCK_BOX_MODES: DockMode[] = ['horizontal', 'vertical'];

function isBox(node: PanelData | BoxData): node is BoxData {
  return 'children' in node;
}

function subtreeRef(node: PanelData | BoxData): ClosedSubtreeRef {
  return isBox(node) ? {id: node.id, isBox: true, mode: node.mode} : {id: node.id, isBox: false};
}

/**
 * Build a history record for a tab that is still present in its panel.
 * @param tab The runtime tab about to be removed.
 * @param saveTab Optional serializer from `LayoutProps.saveTab`.
 */
export function captureClosedTab(
  tab: TabData,
  saveTab?: (tab: TabData) => TabBase
): ClosedTabRecord | null {
  const panel = tab.parent;
  if (!panel || !panel.parent) {
    return null;
  }
  const idx = panel.tabs.indexOf(tab);
  const levels: ClosedAnchorLevel[] = [];
  let box: BoxData = panel.parent;
  let child: PanelData | BoxData = panel;
  while (box) {
    const pos = box.children.indexOf(child);
    const level: ClosedAnchorLevel = {boxId: box.id, mode: box.mode};
    if (pos >= 0) {
      const right = box.children[pos + 1];
      const left = box.children[pos - 1];
      if (right) {
        level.right = subtreeRef(right);
      }
      if (left) {
        level.left = subtreeRef(left);
      }
    }
    levels.push(level);
    child = box;
    box = box.parent;
  }
  return {
    tab: saveTab ? saveTab(tab) : {id: tab.id},
    group: tab.group,
    panelId: panel.id,
    leftId: idx > 0 ? panel.tabs[idx - 1].id : undefined,
    rightId: idx >= 0 && idx + 1 < panel.tabs.length ? panel.tabs[idx + 1].id : undefined,
    layer: panel.parent.mode,
    levels,
  };
}

function cloneBox(box: BoxData): BoxData {
  const children = box.children.map((child) =>
    isBox(child) ? cloneBox(child) : {...child, tabs: child.tabs.concat()} as PanelData
  );
  const newBox = {...box, children} as BoxData;
  for (const child of children) {
    child.parent = newBox;
  }
  return newBox;
}

/** Deep-clone the box tree while keeping resolved tab references untouched. */
function cloneLayout(layout: LayoutData): LayoutData {
  return {
    ...layout,
    dockbox: cloneBox(layout.dockbox),
    floatbox: cloneBox(layout.floatbox),
    windowbox: cloneBox(layout.windowbox),
    maxbox: cloneBox(layout.maxbox),
  };
}

function insertIntoPanel(layout: LayoutData, panel: PanelData, tab: TabData, idx: number): LayoutData {
  const tabs = panel.tabs.concat();
  tabs.splice(idx, 0, tab);
  const newPanel: PanelData = {...panel, tabs, activeId: tab.id};
  return Algorithm.replacePanel(layout, panel, newPanel);
}

/**
 * Place a freshly loaded tab into a copy of the current layout.
 *
 * 1. When the original panel still exists in the dockbox, insert before the
 *    surviving right neighbor, otherwise after the surviving left neighbor,
 *    otherwise append to that panel.
 * 2. Otherwise walk the captured ancestor levels nearest-first and, right
 *    neighbor before left, rebuild a panel beside the first surviving adjacent
 *    subtree using the level's original split direction.
 * 3. Without any anchor, append to the first same-group panel or create a new
 *    panel at the end of the dockbox.
 *
 * Floating, maximized and popup closures fall back to the dockbox rules; no
 * independent window is recreated. The returned tab becomes the active tab of
 * its panel.
 *
 * @returns A fixed layout copy, or null when no placement is possible.
 */
export function placeReopenedTab(
  layout: LayoutData,
  tab: TabData,
  record: ClosedTabRecord,
  groups?: {[key: string]: TabGroup}
): LayoutData | null {
  const work = cloneLayout(layout);
  tab.parent = null;

  // 1. original panel still alive in the dockbox
  const samePanel = Algorithm.find(
    work, record.panelId, Algorithm.Filter.Docked | Algorithm.Filter.Panel
  ) as PanelData;
  if (samePanel && !isBox(samePanel)) {
    let idx = -1;
    if (record.rightId) {
      const pos = samePanel.tabs.findIndex((item) => item.id === record.rightId);
      if (pos >= 0) {
        idx = pos;
      }
    }
    if (idx < 0 && record.leftId) {
      const pos = samePanel.tabs.findIndex((item) => item.id === record.leftId);
      if (pos >= 0) {
        idx = pos + 1;
      }
    }
    if (idx < 0) {
      idx = samePanel.tabs.length;
    }
    return Algorithm.fixLayoutData(insertIntoPanel(work, samePanel, tab, idx), groups);
  }

  // 2. nearest surviving adjacent subtree, right before left at every level
  for (const level of record.levels) {
    if (!DOCK_BOX_MODES.includes(level.mode)) {
      // closures in float/window/maximize layers always use the dockbox fallback
      break;
    }
    for (const side of ['right', 'left'] as const) {
      const ref = level[side];
      if (!ref) {
        continue;
      }
      const node = Algorithm.find(
        work, ref.id,
        Algorithm.Filter.Docked | Algorithm.Filter.Box | Algorithm.Filter.Panel
      ) as BoxData | PanelData;
      if (!node || isBox(node) !== ref.isBox) {
        continue;
      }
      const horizontal = level.mode === 'horizontal';
      // A right neighbor was after us, so rebuild before it; a left neighbor was
      // before us, so rebuild after it. This preserves the original front/back
      // direction and the split orientation captured for this level.
      const direction = side === 'right'
        ? (horizontal ? 'left' : 'top')
        : (horizontal ? 'right' : 'bottom');
      const newPanel: PanelData = {tabs: [tab], group: tab.group, activeId: tab.id};
      const next = isBox(node)
        ? Algorithm.dockPanelToBox(work, newPanel, node as BoxData, direction)
        : Algorithm.dockPanelToPanel(work, newPanel, node as PanelData, direction);
      if (next !== work) {
        return Algorithm.fixLayoutData(next, groups);
      }
    }
  }

  // 3. no anchor: first same-group panel, otherwise a new panel at dockbox end
  const sameGroup = Algorithm.find(
    work,
    (item) => 'tabs' in item && (item as PanelData).group === tab.group,
    Algorithm.Filter.Docked | Algorithm.Filter.Panel
  ) as PanelData;
  let next: LayoutData;
  if (sameGroup && !isBox(sameGroup)) {
    next = insertIntoPanel(work, sameGroup, tab, sameGroup.tabs.length);
  } else {
    const root = work.dockbox;
    const newPanel: PanelData = {tabs: [tab], group: tab.group, activeId: tab.id, size: 200};
    const newRoot: BoxData = {...root, children: root.children.concat(newPanel)};
    newPanel.parent = newRoot;
    next = {...work, dockbox: newRoot};
  }
  return Algorithm.fixLayoutData(next, groups);
}
