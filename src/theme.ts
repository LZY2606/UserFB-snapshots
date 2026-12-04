import {EditorView} from "@codemirror/view"
import {StyleModule} from "style-mod"

export const externalTheme = EditorView.styleModule.of(new StyleModule({
  ".cm-mergeView": {
    overflowY: "auto",
  },
  ".cm-mergeViewEditors": {
    display: "flex",
    alignItems: "stretch",
  },
  ".cm-mergeViewEditor": {
    flexGrow: 1,
    flexBasis: 0,
    overflow: "hidden"
  },
  ".cm-merge-revert": {
    width: "1.6em",
    flexGrow: 0,
    flexShrink: 0,
    position: "relative"
  },
  ".cm-merge-revert button": {
    position: "absolute",
    display: "block",
    width: "100%",
    boxSizing: "border-box",
    textAlign: "center",
    background: "none",
    border: "none",
    font: "inherit",
    cursor: "pointer"
  },
  ".cm-baseConflict": {
    background: "rgba(245, 176, 32, .30)",
    outline: "1px solid rgba(196, 128, 0, .95)",
    outlineOffset: "-1px",
    borderRadius: "2px"
  },
  ".cm-baseConflictLine": {
    backgroundColor: "rgba(245, 176, 32, .10)"
  },
  ".cm-baseConflictBar": {
    display: "flex",
    flexDirection: "column",
    gap: "6px",
    padding: "6px 10px",
    borderBottom: "1px solid #d9d9d9",
    background: "#fff8ec",
    color: "#4a3a12",
    fontSize: "12px",
    lineHeight: "1.4",
    fontFamily: "inherit"
  },
  ".cm-baseConflictHeader": {
    display: "flex",
    alignItems: "center",
    justifyContent: "space-between",
    gap: "8px",
    flexWrap: "wrap"
  },
  ".cm-baseConflictTitle": {
    fontWeight: "600",
    color: "#8a5a00"
  },
  ".cm-baseConflictNav": {
    display: "flex",
    gap: "4px"
  },
  ".cm-baseConflictNavButton": {
    font: "inherit",
    fontSize: "12px",
    padding: "2px 8px",
    borderRadius: "4px",
    border: "1px solid #c9a24b",
    background: "#fff",
    color: "#7a5300",
    cursor: "pointer"
  },
  ".cm-baseConflictNavButton:disabled": {
    opacity: ".45",
    cursor: "not-allowed"
  },
  ".cm-baseConflictList": {
    display: "flex",
    flexDirection: "column",
    gap: "4px"
  },
  ".cm-baseConflictItem": {
    display: "flex",
    alignItems: "center",
    gap: "8px",
    flexWrap: "wrap"
  },
  ".cm-baseConflictLabel": {
    minWidth: "4.5em",
    color: "#6b5a2e"
  },
  ".cm-baseConflictAccept": {
    font: "inherit",
    fontSize: "12px",
    padding: "2px 12px",
    borderRadius: "4px",
    border: "1px solid",
    background: "#fff",
    cursor: "pointer"
  },
  ".cm-baseConflictAccept.cm-keepLeft": {
    borderColor: "#c0392b",
    color: "#c0392b"
  },
  ".cm-baseConflictAccept.cm-keepRight": {
    borderColor: "#1e7e34",
    color: "#1e7e34"
  },
  ".cm-baseConflictAccept:hover": {
    background: "rgba(0, 0, 0, .04)"
  },
  ".cm-baseConflictAccept:disabled": {
    opacity: ".45",
    cursor: "not-allowed"
  },
  ".cm-baseConflictEmpty": {
    color: "#6b5a2e"
  },
  ".cm-baseConflictWarning": {
    color: "#b00020",
    fontWeight: "600"
  }
}))

export const baseTheme = EditorView.baseTheme({
  ".cm-mergeView & .cm-scroller, .cm-mergeView &": {
    height: "auto !important",
    overflowY: "visible !important"
  },

  "&.cm-merge-a .cm-changedLine, .cm-deletedChunk": {
    backgroundColor: "rgba(160, 128, 100, .08)"
  },
  "&.cm-merge-b .cm-changedLine, .cm-inlineChangedLine": {
    backgroundColor: "rgba(100, 160, 128, .08)"
  },

  "&light.cm-merge-a .cm-changedText, &light .cm-deletedChunk .cm-deletedText": {
    background: "linear-gradient(#ee443366, #ee443366) bottom/100% 2px no-repeat",
  },

  "&dark.cm-merge-a .cm-changedText, &dark .cm-deletedChunk .cm-deletedText": {
    background: "linear-gradient(#ffaa9966, #ffaa9966) bottom/100% 2px no-repeat",
  },

  "&light.cm-merge-b .cm-changedText": {
    background: "linear-gradient(#22bb22aa, #22bb22aa) bottom/100% 2px no-repeat",
  },

  "&dark.cm-merge-b .cm-changedText": {
    background: "linear-gradient(#88ff88aa, #88ff88aa) bottom/100% 2px no-repeat",
  },

  "&.cm-merge-b .cm-deletedText": {
    background: "#ff000033"
  },

  ".cm-insertedLine, .cm-deletedLine, .cm-deletedLine del": {
    textDecoration: "none"
  },

  ".cm-deletedChunk": {
    paddingLeft: "6px",
    "& .cm-chunkButtons": {
      position: "absolute",
      insetInlineEnd: "5px"
    },
    "& button": {
      border: "none",
      cursor: "pointer",
      color: "white",
      margin: "0 2px",
      borderRadius: "3px",
      "&[name=accept]": { background: "#2a2" },
      "&[name=reject]": { background: "#d43" }
    },
  },

  ".cm-collapsedLines": {
    padding: "5px 5px 5px 10px",
    cursor: "pointer",
    "&:before": {
      content: '"⦚"',
      marginInlineEnd: "7px"
    },
    "&:after": {
      content: '"⦚"',
      marginInlineStart: "7px"
    },
  },
  "&light .cm-collapsedLines": {
    color: "#444",
    background: "linear-gradient(to bottom, transparent 0, #f3f3f3 30%, #f3f3f3 70%, transparent 100%)"
  },
  "&dark .cm-collapsedLines": {
    color: "#ddd",
    background: "linear-gradient(to bottom, transparent 0, #222 30%, #222 70%, transparent 100%)"
  },

  ".cm-changeGutter": { width: "3px", paddingLeft: "1px" },
  "&light.cm-merge-a .cm-changedLineGutter, &light .cm-deletedLineGutter": { background: "#e43" },
  "&dark.cm-merge-a .cm-changedLineGutter, &dark .cm-deletedLineGutter": { background: "#fa9" },
  "&light.cm-merge-b .cm-changedLineGutter": { background: "#2b2" },
  "&dark.cm-merge-b .cm-changedLineGutter": { background: "#8f8" },
  ".cm-inlineChangedLineGutter": { background: "#75d" }
})
