// Task contracts for YGUnitMinContent / YGNodeStyleSetWidthMinContent.
//
// Registered groups (see task_support/driver.c):
//   intrinsic - API read-back/copy, the specified numeric examples, nesting,
//               padding/border/margins, hidden/absolute items, leaf precedence
//   percent   - normal percentage control, circular percentage handling,
//               external-width percentage references, descendant % bounds
//   cache     - continuous same-tree calls vs freshly built equivalent trees,
//               cache-hit reuse and dirty text re-layout
//
// This file deliberately defines no main(): driver.c supplies it.

#include "check.h"

#include <yoga/Yoga.h>

#include <cmath>
#include <cstdio>
#include <string>

namespace {

bool nearFloat(float actual, float expected, float eps = 0.02f) {
  return std::fabs(actual - expected) <= eps;
}

// State shared with measure callbacks through YGNodeSetContext.
struct TextState {
  float minWidth;
  float maxWidth;
  int minContentCalls = 0;
  int regularCalls = 0;
  int atMostZeroCalls = 0;
};

YGSize regularTextMeasure(
    YGNodeConstRef node,
    float width,
    YGMeasureMode widthMode,
    float /*height*/,
    YGMeasureMode /*heightMode*/) {
  auto* state = static_cast<TextState*>(YGNodeGetContext(node));
  ++state->regularCalls;
  if (widthMode == YGMeasureModeAtMost && width == 0.0f) {
    ++state->atMostZeroCalls;
    return {state->minWidth, 12.0f};
  }
  if (widthMode == YGMeasureModeUndefined) {
    return {state->maxWidth, 12.0f};
  }
  return {std::min(state->maxWidth, width), 12.0f};
}

YGSize minContentTextMeasure(
    YGNodeConstRef node,
    float /*width*/,
    YGMeasureMode /*widthMode*/,
    float /*height*/,
    YGMeasureMode /*heightMode*/) {
  auto* state = static_cast<TextState*>(YGNodeGetContext(node));
  ++state->minContentCalls;
  return {state->minWidth, 12.0f};
}

struct Metrics {
  float rootWidth = 0.0f;
  float firstWidth = 0.0f;
  float firstLeft = 0.0f;
  float secondWidth = 0.0f;
  float secondLeft = 0.0f;
  int widthUnit = -1;
};

Metrics readMetrics(YGNodeRef root, YGNodeRef first, YGNodeRef second) {
  return {
      YGNodeLayoutGetWidth(root),
      first ? YGNodeLayoutGetWidth(first) : 0.0f,
      first ? YGNodeLayoutGetLeft(first) : 0.0f,
      second ? YGNodeLayoutGetWidth(second) : 0.0f,
      second ? YGNodeLayoutGetLeft(second) : 0.0f,
      static_cast<int>(YGNodeStyleGetWidth(root).unit)};
}

int checkMetricsMatch(const char* tag, const Metrics& actual, const Metrics& expected) {
  TASK_CHECK(nearFloat(actual.rootWidth, expected.rootWidth));
  TASK_CHECK(nearFloat(actual.firstWidth, expected.firstWidth));
  TASK_CHECK(nearFloat(actual.firstLeft, expected.firstLeft));
  TASK_CHECK(nearFloat(actual.secondWidth, expected.secondWidth));
  TASK_CHECK(nearFloat(actual.secondLeft, expected.secondLeft));
  TASK_CHECK(actual.widthUnit == expected.widthUnit);
  std::printf("  [%s] root=%.2f firstW=%.2f firstL=%.2f secondW=%.2f "
             "secondL=%.2f unit=%d\n",
             tag,
             actual.rootWidth,
             actual.firstWidth,
             actual.firstLeft,
             actual.secondWidth,
             actual.secondLeft,
             actual.widthUnit);
  return 0;
}

// Parameterized equivalent tree used by the cache continuity checks. Every
// phase of the long-lived tree is compared against a tree built once with the
// same final style/content and laid out a single time.
struct Scenario {
  int widthUnit;  // 0 = min-content, 1 = max-content, 2 = auto
  bool gapPercent;
  float gapLength;
  float textMinWidth;
  float externalWidth;
  bool shrinkZero;
};

Metrics buildFreshScenario(const Scenario& scenario) {
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  if (scenario.widthUnit == 0) {
    YGNodeStyleSetWidthMinContent(root);
  } else if (scenario.widthUnit == 1) {
    YGNodeStyleSetWidthMaxContent(root);
  } else {
    YGNodeStyleSetWidthAuto(root);
  }
  if (scenario.gapPercent) {
    YGNodeStyleSetGapPercent(root, YGGutterColumn, scenario.gapLength);
  } else {
    YGNodeStyleSetGap(root, YGGutterColumn, scenario.gapLength);
  }

  auto* text = new TextState{scenario.textMinWidth, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, text);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetMinWidth(first, 0.0f);
  YGNodeStyleSetFlexGrow(first, 0.0f);
  YGNodeStyleSetFlexShrink(first, scenario.shrinkZero ? 0.0f : 1.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexGrow(second, 0.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(
      root, scenario.externalWidth, YGUndefined, YGDirectionLTR);
  Metrics metrics = readMetrics(root, first, second);

  YGNodeFreeRecursive(root);
  delete text;
  return metrics;
}

// ---------------------------------------------------------------------------
// intrinsic group
// ---------------------------------------------------------------------------

int case_intrinsic_api_unit_copy() {
  YGNodeRef node = YGNodeNew();
  YGNodeStyleSetWidthMinContent(node);

  const YGValue width = YGNodeStyleGetWidth(node);
  TASK_CHECK(width.unit == YGUnitMinContent);
  TASK_CHECK(YGUnitToString(YGUnitMinContent) != nullptr);
  TASK_CHECK(std::string(YGUnitToString(YGUnitMinContent)) == "min-content");

  // The keyword round-trips through the style value pool and style copy.
  YGNodeRef copy = YGNodeNew();
  YGNodeCopyStyle(copy, node);
  TASK_CHECK(YGNodeStyleGetWidth(copy).unit == YGUnitMinContent);

  // Switching units reads back the correct keyword each time and the setter
  // comparison/dirty path accepts the transition.
  YGNodeStyleSetWidthMaxContent(copy);
  TASK_CHECK(YGNodeStyleGetWidth(copy).unit == YGUnitMaxContent);
  YGNodeStyleSetWidthFitContent(copy);
  TASK_CHECK(YGNodeStyleGetWidth(copy).unit == YGUnitFitContent);
  YGNodeStyleSetWidthMinContent(copy);
  TASK_CHECK(YGNodeStyleGetWidth(copy).unit == YGUnitMinContent);
  YGNodeStyleSetWidthAuto(copy);
  TASK_CHECK(YGNodeStyleGetWidth(copy).unit == YGUnitAuto);
  YGNodeStyleSetWidthPercent(copy, 50.0f);
  TASK_CHECK(YGNodeStyleGetWidth(copy).unit == YGUnitPercent);
  TASK_CHECK(nearFloat(YGNodeStyleGetWidth(copy).value, 50.0f));

  // The new unit is width-only: height / min-width / max-width / flex-basis
  // keep their existing units and the MinContent keyword is confined to the
  // width dimension.
  YGNodeStyleSetHeight(node, 24.0f);
  YGNodeStyleSetMinWidth(node, 8.0f);
  YGNodeStyleSetMaxWidthPercent(node, 80.0f);
  YGNodeStyleSetFlexBasisMaxContent(node);
  TASK_CHECK(YGNodeStyleGetWidth(node).unit == YGUnitMinContent);
  TASK_CHECK(YGNodeStyleGetHeight(node).unit == YGUnitPoint);
  TASK_CHECK(YGNodeStyleGetMinWidth(node).unit == YGUnitPoint);
  TASK_CHECK(YGNodeStyleGetMaxWidth(node).unit == YGUnitPercent);
  TASK_CHECK(YGNodeStyleGetFlexBasis(node).unit == YGUnitMaxContent);

  YGNodeFree(node);
  YGNodeFree(copy);
  return 0;
}

int case_intrinsic_headline_percent_gap() {
  // Spec example A: row + nowrap + width: min-content, column-gap 10%,
  // first measured leaf min-content 30 / max-content 90 with width 50% and
  // explicit min-width 0, second fixed 40; no grow/shrink; flex-start.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetFlexWrap(root, YGWrapNoWrap);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGapPercent(root, YGGutterColumn, 10.0f);

  TextState firstState{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, &firstState);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetMinWidth(first, 0.0f);
  YGNodeStyleSetFlexGrow(first, 0.0f);
  YGNodeStyleSetFlexShrink(first, 0.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexGrow(second, 0.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  TASK_CHECK(YGNodeStyleGetWidth(root).unit == YGUnitMinContent);
  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);

  // Probe treats the circular 10% gap as 0 and the 50% width child as its
  // 30 min-content contribution: intrinsic border-box width = 30 + 40 = 70.
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
  TASK_CHECK(firstState.minContentCalls >= 1);

  // Formal layout resolves percentages against the final 70 content box:
  // first width 50% -> 35; gap 10% -> 7; second left = 35 + 7 = 42.
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 35.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(second), 40.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(second), 42.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(first), 0.0f));

  YGNodeFreeRecursive(root);
  return 0;
}

int case_intrinsic_headline_point_gap() {
  // Spec example B: same tree but a fixed point column-gap of 10. The probe
  // adds the fixed gap: 30 + 40 + 10 = 80; formal layout gives first 50% of
  // 80 = 40 and second left = 40 + 10 = 50.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGap(root, YGGutterColumn, 10.0f);

  TextState firstState{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, &firstState);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetMinWidth(first, 0.0f);
  YGNodeStyleSetFlexShrink(first, 0.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 80.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 40.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(second), 40.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(second), 50.0f));

  YGNodeFreeRecursive(root);
  return 0;
}

int case_intrinsic_wrap_max_vs_nowrap_sum() {
  // Spec example C: gap 10, two min-content contributions 30 and 50.
  // wrap -> max single contribution = 50; nowrap -> sum + gap = 90.
  auto build = [](YGWrap wrap) -> float {
    YGNodeRef root = YGNodeNew();
    YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
    YGNodeStyleSetWidthMinContent(root);
    YGNodeStyleSetFlexWrap(root, wrap);
    YGNodeStyleSetGap(root, YGGutterColumn, 10.0f);

    YGNodeRef first = YGNodeNew();
    YGNodeSetMinContentWidth(first, 30.0f);
    YGNodeInsertChild(root, first, 0);
    YGNodeRef second = YGNodeNew();
    YGNodeSetMinContentWidth(second, 50.0f);
    YGNodeInsertChild(root, second, 1);

    YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
    const float width = YGNodeLayoutGetWidth(root);
    YGNodeFreeRecursive(root);
    return width;
  };

  TASK_CHECK(nearFloat(build(YGWrapWrap), 50.0f));
  TASK_CHECK(nearFloat(build(YGWrapWrapReverse), 50.0f));
  TASK_CHECK(nearFloat(build(YGWrapNoWrap), 90.0f));

  // Same-tree wrap -> nowrap switch re-probes and gives 90.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetFlexWrap(root, YGWrapWrap);
  YGNodeStyleSetGap(root, YGGutterColumn, 10.0f);
  YGNodeRef first = YGNodeNew();
  YGNodeSetMinContentWidth(first, 30.0f);
  YGNodeInsertChild(root, first, 0);
  YGNodeRef second = YGNodeNew();
  YGNodeSetMinContentWidth(second, 50.0f);
  YGNodeInsertChild(root, second, 1);
  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 50.0f));
  YGNodeStyleSetFlexWrap(root, YGWrapNoWrap);
  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 90.0f));
  YGNodeFreeRecursive(root);
  return 0;
}

int case_intrinsic_nested_mincontent() {
  // Nested width: min-content container follows the same aggregation:
  // inner = 30 + 40 + 10(gap) = 80; outer adds fixed sibling 20 and its
  // own gap 2: 80 + 20 + 2 = 102.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGap(root, YGGutterColumn, 2.0f);

  YGNodeRef inner = YGNodeNew();
  YGNodeStyleSetFlexDirection(inner, YGFlexDirectionRow);
  YGNodeStyleSetWidthMinContent(inner);
  YGNodeStyleSetGap(inner, YGGutterColumn, 10.0f);
  YGNodeRef innerLeaf = YGNodeNew();
  YGNodeSetMinContentWidth(innerLeaf, 30.0f);
  YGNodeInsertChild(inner, innerLeaf, 0);
  YGNodeRef innerFixed = YGNodeNew();
  YGNodeStyleSetWidth(innerFixed, 40.0f);
  YGNodeInsertChild(inner, innerFixed, 1);
  YGNodeInsertChild(root, inner, 0);

  YGNodeRef outerFixed = YGNodeNew();
  YGNodeStyleSetWidth(outerFixed, 20.0f);
  YGNodeInsertChild(root, outerFixed, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(inner), 80.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 102.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(outerFixed), 82.0f));

  YGNodeFreeRecursive(root);
  return 0;
}

int case_intrinsic_padding_border_margins() {
  // Child contributions include horizontal margins; the container adds its
  // own padding and border. c1: 30 + margins(5+7)=42; c2: 40; sum 82;
  // root padding 10+10 and border 2+2 add 24 -> border-box width 106.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetPadding(root, YGEdgeLeft, 10.0f);
  YGNodeStyleSetPadding(root, YGEdgeRight, 10.0f);
  YGNodeStyleSetBorder(root, YGEdgeLeft, 2.0f);
  YGNodeStyleSetBorder(root, YGEdgeRight, 2.0f);

  YGNodeRef first = YGNodeNew();
  YGNodeStyleSetWidth(first, 30.0f);
  YGNodeStyleSetMargin(first, YGEdgeLeft, 5.0f);
  YGNodeStyleSetMargin(first, YGEdgeRight, 7.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 106.0f));
  // border 2 + padding 10 + child margin-left 5.
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(first), 17.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 30.0f));

  YGNodeFreeRecursive(root);
  return 0;
}

int case_intrinsic_hidden_and_absolute() {
  // display:none and position:absolute children do not contribute intrinsic
  // width; the visible static 30 leaf and fixed 40 sibling give 70.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetWidthMinContent(root);

  YGNodeRef visible = YGNodeNew();
  YGNodeStyleSetWidth(visible, 30.0f);
  YGNodeInsertChild(root, visible, 0);

  YGNodeRef hidden = YGNodeNew();
  YGNodeStyleSetWidth(hidden, 100.0f);
  YGNodeStyleSetDisplay(hidden, YGDisplayNone);
  YGNodeInsertChild(root, hidden, 1);

  YGNodeRef absolute = YGNodeNew();
  YGNodeStyleSetWidth(absolute, 100.0f);
  YGNodeStyleSetPositionType(absolute, YGPositionTypeAbsolute);
  YGNodeStyleSetPosition(absolute, YGEdgeLeft, 7.0f);
  YGNodeStyleSetPosition(absolute, YGEdgeTop, 5.0f);
  YGNodeInsertChild(root, absolute, 2);

  YGNodeRef fixed = YGNodeNew();
  YGNodeStyleSetWidth(fixed, 40.0f);
  YGNodeInsertChild(root, fixed, 3);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(hidden), 0.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(absolute), 7.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetTop(absolute), 5.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(fixed), 30.0f));

  YGNodeFreeRecursive(root);
  return 0;
}

int case_intrinsic_leaf_precedence_and_direct_leaf() {
  // (a) Static min-content wins over a measure callback.
  {
    YGNodeRef root = YGNodeNew();
    YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
    YGNodeStyleSetWidthMinContent(root);
    TextState state{30.0f, 90.0f, 0, 0, 0};
    YGNodeRef leaf = YGNodeNew();
    YGNodeSetContext(leaf, &state);
    YGNodeSetMeasureFunc(leaf, regularTextMeasure);
    YGNodeSetMinContentWidth(leaf, 30.0f);
    YGNodeInsertChild(root, leaf, 0);
    YGNodeRef fixed = YGNodeNew();
    YGNodeStyleSetWidth(fixed, 40.0f);
    YGNodeInsertChild(root, fixed, 1);
    YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
    TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
    TASK_CHECK(state.minContentCalls == 0);  // static short-circuits callbacks
    YGNodeFreeRecursive(root);
  }

  // (b) Dedicated min-content measure callback beats the regular callback;
  // the unbounded max-content answer (90) must not be used.
  {
    YGNodeRef root = YGNodeNew();
    YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
    YGNodeStyleSetWidthMinContent(root);
    TextState state{30.0f, 90.0f, 0, 0, 0};
    YGNodeRef leaf = YGNodeNew();
    YGNodeSetContext(leaf, &state);
    YGNodeSetMeasureFunc(leaf, regularTextMeasure);
    YGNodeSetMinContentMeasureFunc(leaf, minContentTextMeasure);
    YGNodeInsertChild(root, leaf, 0);
    YGNodeRef fixed = YGNodeNew();
    YGNodeStyleSetWidth(fixed, 40.0f);
    YGNodeInsertChild(root, fixed, 1);
    YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
    TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
    TASK_CHECK(state.minContentCalls >= 1);
    YGNodeFreeRecursive(root);
  }

  // (c) Without a static value or min-content callback, the regular measure
  // is probed with AtMost 0 and its true min answer (30) is used.
  {
    YGNodeRef root = YGNodeNew();
    YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
    YGNodeStyleSetWidthMinContent(root);
    TextState state{30.0f, 90.0f, 0, 0, 0};
    YGNodeRef leaf = YGNodeNew();
    YGNodeSetContext(leaf, &state);
    YGNodeSetMeasureFunc(leaf, regularTextMeasure);
    YGNodeInsertChild(root, leaf, 0);
    YGNodeRef fixed = YGNodeNew();
    YGNodeStyleSetWidth(fixed, 40.0f);
    YGNodeInsertChild(root, fixed, 1);
    YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
    TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
    TASK_CHECK(state.atMostZeroCalls >= 1);
    YGNodeFreeRecursive(root);
  }

  // (d) The new unit works directly on a measured text-card leaf: its
  // border-box width is the min-content measurement plus its own padding.
  {
    YGNodeRef card = YGNodeNew();
    TextState state{30.0f, 90.0f, 0, 0, 0};
    YGNodeSetContext(card, &state);
    YGNodeSetMeasureFunc(card, regularTextMeasure);
    YGNodeSetMinContentMeasureFunc(card, minContentTextMeasure);
    YGNodeStyleSetWidthMinContent(card);
    YGNodeStyleSetPadding(card, YGEdgeLeft, 4.0f);
    YGNodeStyleSetPadding(card, YGEdgeRight, 4.0f);
    YGNodeCalculateLayout(card, YGUndefined, YGUndefined, YGDirectionLTR);
    TASK_CHECK(YGNodeStyleGetWidth(card).unit == YGUnitMinContent);
    TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(card), 38.0f));
    YGNodeFree(card);
  }

  return 0;
}

// ---------------------------------------------------------------------------
// percent group
// ---------------------------------------------------------------------------

int case_percent_normal_control() {
  // Existing percentage behavior must be untouched: fixed-width row with a
  // 50% child and a fixed 30 sibling plus 10 column gap.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetWidth(root, 200.0f);
  YGNodeStyleSetHeight(root, 40.0f);
  YGNodeStyleSetGap(root, YGGutterColumn, 10.0f);

  YGNodeRef first = YGNodeNew();
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetHeight(first, 20.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 30.0f);
  YGNodeStyleSetHeight(second, 20.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 100.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(second), 110.0f));

  YGNodeStyleSetWidth(root, 300.0f);
  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 150.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(second), 160.0f));

  YGNodeFreeRecursive(root);
  return 0;
}

int case_percent_circular_gap_overflow() {
  // The percent-gap headline tree also proves the ordering rule: after the
  // intrinsic width 70 is derived, the formal pass resolves the 10% gap and
  // 50% child width against the final content box. The resulting content
  // (35 + 7 gap + 40 = 82) may overflow the 70 container; the overflow must
  // not feed back into the intrinsic width.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGapPercent(root, YGGutterColumn, 10.0f);

  TextState state{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, &state);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetMinWidth(first, 0.0f);
  YGNodeStyleSetFlexShrink(first, 0.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 35.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(second), 42.0f));
  const float secondRight =
      YGNodeLayoutGetLeft(second) + YGNodeLayoutGetWidth(second);
  TASK_CHECK(nearFloat(secondRight, 82.0f));
  TASK_CHECK(secondRight > YGNodeLayoutGetWidth(root) + 1.0f);  // allowed overflow

  YGNodeFreeRecursive(root);
  return 0;
}

int case_percent_external_reference() {
  // The min-content node's OWN percentage padding resolves against the
  // externally determined parent width (200), not the unknown probe width:
  // 30 content + 10% + 10% padding (20 + 20) = 70 border-box.
  {
    YGNodeRef parent = YGNodeNew();
    YGNodeStyleSetWidth(parent, 200.0f);
    YGNodeStyleSetFlexDirection(parent, YGFlexDirectionRow);

    YGNodeRef node = YGNodeNew();
    YGNodeStyleSetWidthMinContent(node);
    YGNodeStyleSetPaddingPercent(node, YGEdgeLeft, 10.0f);
    YGNodeStyleSetPaddingPercent(node, YGEdgeRight, 10.0f);
    YGNodeRef leaf = YGNodeNew();
    YGNodeSetMinContentWidth(leaf, 30.0f);
    YGNodeInsertChild(node, leaf, 0);
    YGNodeInsertChild(parent, node, 0);

    YGNodeCalculateLayout(parent, YGUndefined, YGUndefined, YGDirectionLTR);
    TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(node), 70.0f));
    TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(leaf), 20.0f));
    YGNodeFreeRecursive(parent);
  }

  // The min-content node's OWN percentage margins likewise use the external
  // reference: 10% of 200 = 20 each side; its border-box width stays 30 and
  // its positioned left within the parent is the leading margin 20.
  {
    YGNodeRef parent = YGNodeNew();
    YGNodeStyleSetWidth(parent, 200.0f);
    YGNodeStyleSetFlexDirection(parent, YGFlexDirectionRow);

    YGNodeRef node = YGNodeNew();
    YGNodeStyleSetWidthMinContent(node);
    YGNodeStyleSetFlexShrink(node, 0.0f);
    YGNodeStyleSetMarginPercent(node, YGEdgeLeft, 10.0f);
    YGNodeStyleSetMarginPercent(node, YGEdgeRight, 10.0f);
    YGNodeRef leaf = YGNodeNew();
    YGNodeSetMinContentWidth(leaf, 30.0f);
    YGNodeInsertChild(node, leaf, 0);
    YGNodeInsertChild(parent, node, 0);

    YGNodeCalculateLayout(parent, YGUndefined, YGUndefined, YGDirectionLTR);
    TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(node), 30.0f));
    TASK_CHECK(nearFloat(YGNodeLayoutGetLeft(node), 20.0f));
    YGNodeFreeRecursive(parent);
  }

  return 0;
}

int case_percent_descendant_bounds() {
  // A descendant percentage min-width must NOT clamp the intrinsic probe
  // (its reference is the width being solved); the probe contribution stays
  // 30 and the container intrinsic width is 70. In the formal pass the
  // percentage min resolves against the final 70 content box (200% = 140)
  // and the child is allowed to overflow without widening the container.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);

  TextState state{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, &state);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetMinWidthPercent(first, 200.0f);
  YGNodeStyleSetFlexShrink(first, 0.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(first), 140.0f));
  TASK_CHECK(YGNodeLayoutGetWidth(first) > YGNodeLayoutGetWidth(root));

  YGNodeFreeRecursive(root);
  return 0;
}

// ---------------------------------------------------------------------------
// cache group
// ---------------------------------------------------------------------------

int case_cache_repeat_is_cache_hit() {
  // Consecutive identical calls on the same tree return identical results and
  // reuse the formal layout cache (the measured leaf's regular measure
  // callback, which the formal pass invokes for its indefinite height, is
  // not called again on the cached second pass).
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGapPercent(root, YGGutterColumn, 10.0f);

  TextState state{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, &state);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetMinWidth(first, 0.0f);
  YGNodeStyleSetFlexShrink(first, 0.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  const Metrics firstPass = readMetrics(root, first, second);
  TASK_CHECK(nearFloat(firstPass.rootWidth, 70.0f));
  TASK_CHECK(state.regularCalls >= 1);
  const int regularCallsAfterFirst = state.regularCalls;

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  const Metrics secondPass = readMetrics(root, first, second);
  if (checkMetricsMatch("cache-repeat", secondPass, firstPass) != 0) {
    return 1;
  }
  TASK_CHECK(state.regularCalls == regularCallsAfterFirst);

  YGNodeFreeRecursive(root);
  return 0;
}

int case_cache_dirty_text_relayout() {
  // Updating the measured text's min-content and marking the leaf dirty must
  // re-probe and re-layout; the result must match a freshly built equivalent
  // tree, and a further identical call stays stable.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGapPercent(root, YGGutterColumn, 10.0f);

  TextState state{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef text = YGNodeNew();
  YGNodeSetContext(text, &state);
  YGNodeSetMeasureFunc(text, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(text, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(text, 50.0f);
  YGNodeStyleSetMinWidth(text, 0.0f);
  YGNodeStyleSetFlexShrink(text, 0.0f);
  YGNodeInsertChild(root, text, 0);

  YGNodeRef fixed = YGNodeNew();
  YGNodeStyleSetWidth(fixed, 40.0f);
  YGNodeStyleSetFlexShrink(fixed, 0.0f);
  YGNodeInsertChild(root, fixed, 1);

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 70.0f));
  if (checkMetricsMatch(
          "text-before",
          readMetrics(root, text, fixed),
          buildFreshScenario({0, true, 10.0f, 30.0f, YGUndefined, true})) !=
      0) {
    return 1;
  }

  // Content changes: new longest-word min-content 55; mark the measured leaf
  // dirty so propagation invalidates the tree caches.
  state.minWidth = 55.0f;
  YGNodeMarkDirty(text);
  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  TASK_CHECK(nearFloat(YGNodeLayoutGetWidth(root), 95.0f));
  const Metrics afterDirty = readMetrics(root, text, fixed);
  if (checkMetricsMatch(
          "text-after-dirty",
          afterDirty,
          buildFreshScenario({0, true, 10.0f, 55.0f, YGUndefined, true})) !=
      0) {
    return 1;
  }

  YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
  if (checkMetricsMatch(
          "text-after-repeat",
          readMetrics(root, text, fixed),
          afterDirty) != 0) {
    return 1;
  }

  YGNodeFreeRecursive(root);
  return 0;
}

int case_cache_continuous_sequence_matches_fresh() {
  // One long-lived tree driven through the whole required sequence. After
  // every phase the same-tree metrics are compared against a freshly built
  // tree with the identical configuration.
  YGNodeRef root = YGNodeNew();
  YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
  YGNodeStyleSetAlignItems(root, YGAlignFlexStart);
  YGNodeStyleSetWidthMinContent(root);
  YGNodeStyleSetGapPercent(root, YGGutterColumn, 10.0f);

  TextState state{30.0f, 90.0f, 0, 0, 0};
  YGNodeRef first = YGNodeNew();
  YGNodeSetContext(first, &state);
  YGNodeSetMeasureFunc(first, regularTextMeasure);
  YGNodeSetMinContentMeasureFunc(first, minContentTextMeasure);
  YGNodeStyleSetWidthPercent(first, 50.0f);
  YGNodeStyleSetMinWidth(first, 0.0f);
  YGNodeStyleSetFlexGrow(first, 0.0f);
  YGNodeStyleSetFlexShrink(first, 0.0f);
  YGNodeInsertChild(root, first, 0);

  YGNodeRef second = YGNodeNew();
  YGNodeStyleSetWidth(second, 40.0f);
  YGNodeStyleSetFlexGrow(second, 0.0f);
  YGNodeStyleSetFlexShrink(second, 0.0f);
  YGNodeInsertChild(root, second, 1);

  auto layoutSame = [&](float externalWidth) {
    YGNodeCalculateLayout(root, externalWidth, YGUndefined, YGDirectionLTR);
    return readMetrics(root, first, second);
  };

  // Phase 1: percent gap, min-content text 30, indefinite external width.
  Metrics m = layoutSame(YGUndefined);
  TASK_CHECK(nearFloat(m.rootWidth, 70.0f));
  TASK_CHECK(nearFloat(m.firstWidth, 35.0f));
  TASK_CHECK(nearFloat(m.secondLeft, 42.0f));
  if (checkMetricsMatch("seq-1-percent-gap", m,
                        buildFreshScenario({0, true, 10.0f, 30.0f,
                                            YGUndefined, true})) != 0) {
    return 1;
  }
  if (checkMetricsMatch("seq-1-repeat", layoutSame(YGUndefined), m) != 0) {
    return 1;
  }

  // Phase 2: switch the gap to a point value.
  YGNodeStyleSetGap(root, YGGutterColumn, 10.0f);
  m = layoutSame(YGUndefined);
  TASK_CHECK(nearFloat(m.rootWidth, 80.0f));
  TASK_CHECK(nearFloat(m.firstWidth, 40.0f));
  TASK_CHECK(nearFloat(m.secondLeft, 50.0f));
  if (checkMetricsMatch("seq-2-point-gap", m,
                        buildFreshScenario({0, false, 10.0f, 30.0f,
                                            YGUndefined, true})) != 0) {
    return 1;
  }
  if (checkMetricsMatch("seq-2-repeat", layoutSame(YGUndefined), m) != 0) {
    return 1;
  }

  // Phase 3: change the external width; an intrinsic min-content width with
  // no external-reference percentages must not move.
  m = layoutSame(250.0f);
  TASK_CHECK(nearFloat(m.rootWidth, 80.0f));
  if (checkMetricsMatch("seq-3-external-250", m,
                        buildFreshScenario({0, false, 10.0f, 30.0f,
                                            250.0f, true})) != 0) {
    return 1;
  }

  // Phase 4: switch back to a percent gap and a different external width.
  YGNodeStyleSetGapPercent(root, YGGutterColumn, 10.0f);
  m = layoutSame(400.0f);
  TASK_CHECK(nearFloat(m.rootWidth, 70.0f));
  TASK_CHECK(nearFloat(m.secondLeft, 42.0f));
  if (checkMetricsMatch("seq-4-percent-ext400", m,
                        buildFreshScenario({0, true, 10.0f, 30.0f,
                                            400.0f, true})) != 0) {
    return 1;
  }

  // Phase 5: update text content and mark the measured leaf dirty.
  state.minWidth = 55.0f;
  YGNodeMarkDirty(first);
  m = layoutSame(400.0f);
  TASK_CHECK(nearFloat(m.rootWidth, 95.0f));
  if (checkMetricsMatch("seq-5-text-dirty", m,
                        buildFreshScenario({0, true, 10.0f, 55.0f,
                                            400.0f, true})) != 0) {
    return 1;
  }

  // Phase 6: switch the root width keyword to max-content.
  YGNodeStyleSetWidthMaxContent(root);
  m = layoutSame(400.0f);
  if (checkMetricsMatch("seq-6-max-content", m,
                        buildFreshScenario({1, true, 10.0f, 55.0f,
                                            400.0f, true})) != 0) {
    return 1;
  }
  if (checkMetricsMatch("seq-6-repeat", layoutSame(400.0f), m) != 0) {
    return 1;
  }

  // Phase 7: switch to auto.
  YGNodeStyleSetWidthAuto(root);
  m = layoutSame(400.0f);
  if (checkMetricsMatch("seq-7-auto", m,
                        buildFreshScenario({2, true, 10.0f, 55.0f,
                                            400.0f, true})) != 0) {
    return 1;
  }
  if (checkMetricsMatch("seq-7-repeat", layoutSame(400.0f), m) != 0) {
    return 1;
  }

  // Phase 8: switch back to min-content; the tree must behave exactly like a
  // freshly built min-content tree with the updated text.
  YGNodeStyleSetWidthMinContent(root);
  m = layoutSame(400.0f);
  TASK_CHECK(YGNodeStyleGetWidth(root).unit == YGUnitMinContent);
  TASK_CHECK(nearFloat(m.rootWidth, 95.0f));
  if (checkMetricsMatch("seq-8-back-min-content", m,
                        buildFreshScenario({0, true, 10.0f, 55.0f,
                                            400.0f, true})) != 0) {
    return 1;
  }
  if (checkMetricsMatch("seq-8-repeat", layoutSame(400.0f), m) != 0) {
    return 1;
  }

  YGNodeFreeRecursive(root);
  return 0;
}

}  // namespace

const struct task_case task_cases[] = {
    {"intrinsic", "api-unit-getter-copy", case_intrinsic_api_unit_copy},
    {"intrinsic", "headline-percent-gap", case_intrinsic_headline_percent_gap},
    {"intrinsic", "headline-point-gap", case_intrinsic_headline_point_gap},
    {"intrinsic", "wrap-max-vs-nowrap-sum",
     case_intrinsic_wrap_max_vs_nowrap_sum},
    {"intrinsic", "nested-mincontent-containers",
     case_intrinsic_nested_mincontent},
    {"intrinsic", "padding-border-margins",
     case_intrinsic_padding_border_margins},
    {"intrinsic", "hidden-and-absolute-excluded",
     case_intrinsic_hidden_and_absolute},
    {"intrinsic", "leaf-precedence-and-direct-leaf",
     case_intrinsic_leaf_precedence_and_direct_leaf},

    {"percent", "normal-percent-control", case_percent_normal_control},
    {"percent", "circular-percent-gap-overflow",
     case_percent_circular_gap_overflow},
    {"percent", "external-percent-reference",
     case_percent_external_reference},
    {"percent", "descendant-percent-bounds",
     case_percent_descendant_bounds},

    {"cache", "repeat-is-cache-hit", case_cache_repeat_is_cache_hit},
    {"cache", "dirty-text-relayout", case_cache_dirty_text_relayout},
    {"cache", "continuous-sequence-matches-fresh",
     case_cache_continuous_sequence_matches_fresh},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
