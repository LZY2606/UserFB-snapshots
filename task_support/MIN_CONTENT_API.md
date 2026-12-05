# `width: min-content`（`YGUnitMinContent`）使用说明

## 新增 API

在 Yoga 的 C/C++ 核心中新增了一个**只作用于显式 `width`** 的尺寸单位：

```c
typedef enum YGUnit {
    YGUnitUndefined,
    YGUnitPoint,
    YGUnitPercent,
    YGUnitAuto,
    YGUnitMaxContent,
    YGUnitFitContent,
    YGUnitStretch,
    YGUnitMinContent,   // 新增，追加在枚举末尾，既有数值不变
} YGUnit;

// 把节点的显式宽度设为 min-content 关键字（border-box）。
YG_EXPORT void YGNodeStyleSetWidthMinContent(YGNodeRef node);

// 现有 getter 无需改动，会读回新单位：
YGValue w = YGNodeStyleGetWidth(node);
// w.unit == YGUnitMinContent，w.value 为 YGUndefined（与
// YGUnitMaxContent / YGUnitFitContent 等关键字一致）。
```

`YGUnitToString(YGUnitMinContent)` 返回 `"min-content"`。

该单位**只接入 `width`**：`height`、`min-width`、`max-width`、
`flex-basis` 没有也不需要对应的 `Set...MinContent` 接口，它们原有的
point / percent / auto / max-content / fit-content / stretch 行为保持不变。
已有的 `YGNodeStyleSetWidthMaxContent`、`...FitContent`、`...WidthAuto`
以及 CSS Flexbox §4.5 的 auto-min 探测路径均未改动。

## 语义

`YGNodeStyleSetWidthMinContent(node)` 让节点的** border-box 宽度**直接等于
对其正常流子树做一次 min-content 内在探测得到的宽度，调用方不需要先测量
文字再回填固定像素。探测结果在当次布局中作为“确定宽度”喂给原有布局管线，
之后的伸缩、对齐、换行、绝对定位、缓存等全部走原有路径。

探测规则（只沿水平方向汇总）：

- `row` / `row-reverse` + `nowrap`：各正常流子项贡献（含该方向 margin）
  **求和**，并加上**点值** `column-gap`（相邻项之间）。
- `row` / `row-reverse` + `wrap` / `wrap-reverse`：取**单项贡献最大值**
  （子项可以各自换行，不累加 gap）。
- `column` / `column-reverse`：取**单项贡献最大值**。
- 子项贡献包含该方向的 margin；容器再加上自身的 padding 与 border。
- `display: none` 与 `position: absolute` 的子项不贡献内在宽度。
- 固定（point）宽度与点值 min/max 约束照常生效并参与钳制。
- 嵌套的 `width: min-content` 容器递归遵循同一套规则。

叶子节点沿用本仓库已有的 min-content 优先级，不会拿普通无限宽测量结果
（`YGMeasureModeUndefined`）代替 min-content：

1. `YGNodeSetMinContentWidth(node, value)` 静态值（最高优先级，直接短路）；
2. `YGNodeSetMinContentMeasureFunc` 回调（以 `AtMost 0` 调用）；
3. 普通 `YGNodeSetMeasureFunc` 回调，同样以 `AtMost 0` 调用。

循环百分比的处理：

- 后代的百分比 `width` 在这条循环依赖中按 auto 的内容贡献处理；
- 后代的百分比 min/max 不参与探测钳制；
- 循环的百分比 margin、padding、`column-gap` 在探测中按 0 处理；
- 容器**自身**相对外部已确定宽度的百分比 padding/margin 仍按外部参照计算
  （例如 min-content 节点位于固定宽度父容器中）。

得出容器宽度并应用其自身点值 min/max（由正式布局的 `boundAxis` 完成）后，
子项的百分比尺寸与间距再以**最终内容盒宽度**解析；由此产生的溢出是允许
的，溢出不会反过来扩大内在宽度，外部可用宽度也不会被当作内部循环百分比的
参照。

探测过程是只读的：不写布局尺寸/位置、不复用或污染正式布局缓存、不克隆
节点、不替换调用方节点与 context；正式布局阶段仍按原有 clone / ownership
规则处理共享子树。

## 最小示例

```c
#include <yoga/Yoga.h>

// 文本叶子：min-content 30（最长词），max-content 90。
static YGSize textMinMeasure(YGNodeConstRef n, float w, YGMeasureMode wm,
                             float h, YGMeasureMode hm) {
    (void)n; (void)w; (void)wm; (void)h; (void)hm;
    return (YGSize){30.0f, 12.0f};
}

int main(void) {
    YGNodeRef root = YGNodeNew();
    YGNodeStyleSetFlexDirection(root, YGFlexDirectionRow);
    YGNodeStyleSetWidthMinContent(root);          // 容器宽度 = 内在 min-content
    YGNodeStyleSetGap(root, YGGutterColumn, 10); // 点值 gap 参与 nowrap 求和

    YGNodeRef text = YGNodeNew();
    YGNodeSetMinContentMeasureFunc(text, textMinMeasure); // 叶子 min=30
    YGNodeInsertChild(root, text, 0);

    YGNodeRef box = YGNodeNew();
    YGNodeStyleSetWidth(box, 40);                // 固定贡献 40
    YGNodeInsertChild(root, box, 1);

    YGNodeCalculateLayout(root, YGUndefined, YGUndefined, YGDirectionLTR);
    // root 宽度 = 30 + 40 + 10(gap) = 80（border-box）。
    YGNodeFreeRecursive(root);
    return 0;
}
```

对应任务中的数值对照（无 padding/border/margin）：

| 场景 | 内在（容器）宽 | 正式布局 |
| --- | --- | --- |
| row+nowrap，gap=10%，叶子 min=30/max=90 且 width=50%、min-width=0，固定兄弟 40 | 70（%gap 探测为 0；50% 宽按 auto 贡献 30） | 首项 35；gap=7；第二项 left=42 |
| 同上，gap 改为点值 10 | 80 | 首项 40；第二项 left=50 |
| wrap，两项 min 贡献 30/50，点 gap=10 | 50（取最大值） | — |
| 同上改为 nowrap | 90（30+50+10） | — |

文字内容变化后，调用 `YGNodeMarkDirty(textNode)`（测量叶子）再重新
`YGNodeCalculateLayout`，新的 min-content 会重新探测；连续相同调用继续走
Yoga 原有缓存。在 `auto` / `max-content` / `min-content` 之间切换宽度单位
与切换 gap 的百分比/点值一样，都会通过样式比较触发脏传播，结果与新建等价
树一致。

## 测试

```bash
bash task_support/run.sh target    # 编译 task_support/contracts.cpp 并运行
                                   # intrinsic / percent / cache 三组契约
bash task_support/run.sh baseline  # 既有生产布局与缓存对照
```

`task_support/contracts.cpp` 通过 `task_support/check.h` 的
`task_cases` / `task_case_count` 注册 `intrinsic`、`percent`、`cache`
三组用例，使用 `TASK_CHECK` 断言实际尺寸与位置，且不定义 `main`。
