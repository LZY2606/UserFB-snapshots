# 联动 Cel（Linked Cels）格式与用法说明

## 1. 语义

Piskel 的每个时间槽（frame slot）在每个图层（Layer）中持有一个
`pskl.model.Frame`。普通 `duplicateFrameAt` / 复制图层会调用 `Frame#clone()`
得到独立像素。

联动复制（linked duplicate）采用的是**共享同一个可变 `Frame` 实例**：

- 同一个图层内，若干时间槽的 `layer.frames[i]` 指向同一个 `Frame` 对象，
  即它们共用同一张可变画布（cel）。
- 没有定时复制、没有像素快照同步：`SimplePen` 的绘制与 `replay`、
  `Frame#setPixel` / `setPixels` / `clear` 都直接修改这个共享对象，
  所有组员立刻读到一致像素。
- `CachedFrameProcessor` 的缓存键是 `frame.getHash()`（`id-version`）。
  任何像素变更都会让 `version` 递增，因此下一次读取每个组员时都会缓存未命中、
  重新处理并返回新结果。
- 联动组**严格限定在单个图层内**。不同图层即使位于相同时间槽、像素完全相同，
  也不会串组；系统不会因为像素相同而自动合并组。
- 移动帧只是移动时间槽在数组中的位置（连同它引用的 `Frame`）；删除某个组员
  只是移除该数组项。只要还有组员存活，共享 `Frame` 就继续存在，下标变化不会
  让剩余槽指向别的 cel（分组关系基于对象身份，而非下标表）。
- `unlinkCurrentCel()` 只把当前图层、当前槽替换为一份 `Frame#clone()`
  独立 cel；同组其他槽与其他图层不受影响。对本来就独立的槽调用是空操作，
  不产生历史记录。

## 2. 公开控制器 API（`PublicPiskelController`）

```js
// 在 index 时间槽之后插入一个新槽；每个图层的新槽都与该图层 index 槽的
// cel 联动；选中新槽。记录一条 REPLAY 历史（与 duplicateFrameAt 同级）。
pub.duplicateLinkedFrameAt(index);

// 把当前图层 currentFrameIndex 槽从其联动组拆成独立 cel。
// 返回 true 表示确实发生了拆分；独立槽上调用返回 false 且不写历史。
pub.unlinkCurrentCel();

// 返回第 layerIndex 层中与 frameIndex 槽同组的升序下标数组。
// 独立槽返回 [frameIndex]；非法下标返回 []。
pub.getLinkedFrameIndices(layerIndex, frameIndex);
```

底层 `PiskelController` 对应方法：`duplicateLinkedFrameAt(index)`、
`unlinkCelAt(layerIndex, frameIndex)`、`getLinkedFrameIndices(layerIndex, frameIndex)`；
纯逻辑在 `src/js/model/LinkedCels.js`。

普通 `duplicateFrameAt` 保持原有行为（克隆独立像素）；`LayerUtils.clone`
（复制整个图层）现在会为源图层中共享同一 `Frame` 的槽复用同一个克隆
`Frame`——新图层内部联动关系保留，但与原图层不共享任何可变 cel。

## 3. `.piskel` 文本文件格式（JSON Serializer/Deserializer）

顶层结构不变：

```json
{
  "modelVersion": 2,
  "piskel": {
    "name": "...",
    "description": "...",
    "fps": 12,
    "width": 32,
    "height": 32,
    "layers": ["<layer JSON string>", "..."]
  }
}
```

每个 layer 仍是一个 JSON 字符串，其对象在原有字段
（`name` / `opacity` / `frameCount` / `chunks`）之外新增：

```json
"linkedCelGroups": [[0, 1], [3, 4]]
```

- `linkedCelGroups` 是**按本图层槽位下标的联动组数组**；每个组是至少 2 个
  升序下标，表示这些槽共享同一张 cel。
- 没有任何联动时为 `[]`（新文件也会写出该字段）。
- PNG chunks / spritesheet 的像素含义完全不变：仍然是每个时间槽一个图像单元；
  联动槽在 PNG 中是相同的单元像素，联动关系只由 `linkedCelGroups` 表达。
- 反序列化时，每个槽先从 PNG 解码出各自独立的 `Frame`，随后
  `LinkedCels.applyGroups` 把每个组首槽的 `Frame` 引用别名到其余槽，
  在**本次加载的文档内**重建共享。每次加载都创建全新的 `Frame`，
  不同次加载之间、加载文档与加载前文档之间绝不共用可变 cel。
- 旧文件（没有 `linkedCelGroups` 字段，或字段缺失）按全部槽独立处理；
  两个像素相同的独立图像往返后仍然独立。`modelVersion` 仍为 `2`，
  旧版 Deserializer 会忽略不认识的新字段。

## 4. 历史快照二进制格式（ArrayBufferSerializer/Deserializer）

`HistoryService` 默认使用 ArrayBuffer 序列化器保存快照（初始快照与每 50 条
状态的自动快照）。原有二进制布局（META + descriptor + 各图层 name/PNG
data URI）保持不变，在整个 buffer 末尾追加一个可选 trailer：

```
[ link table payload : ASCII JSON ][ magic : 4 bytes "PLK1" ][ payload length : uint32 LE ]
```

- payload 是与 JSON 格式同形的按图层分组表：
  `JSON.stringify(LinkedCels.serializeGroups(piskel))`，例如
  `[[[0,1]],[],[[0,2]]]`（第 0 层有组 `[0,1]`，第 1 层无组，第 2 层有组
  `[0,2]`）。
- payload 长度为奇数时补一个尾随空格（合法 JSON 空白），保证整个
  ArrayBuffer 字节数为偶数（反序列化器会用 `Uint16Array` 包裹整个 buffer）。
- magic 为字节 `0x50 0x4c 0x4b 0x31`（`PLK1`）；长度为小端 uint32。
- 反序列化器从末尾读取长度与 magic；没有 trailer（旧快照/旧数据）或校验失败时
  返回空分组表，所有槽按独立 cel 处理。

## 5. 历史（HistoryService）行为

- 联动复制与有效的解除各通过 `PublicPiskelController` 的
  `PISKEL_SAVE_STATE` REPLAY 通道记录**一条**状态；重放函数分别是
  原始 `PiskelController#duplicateLinkedFrameAt(index)` 与
  `PiskelController#unlinkCelAt(layerIndex, frameIndex)`，参数为记录时的
  下标，因此撤销/重做沿现有线性历史重建联动。
- 绘画仍沿用原有笔触记录（`SimplePen#replay` 作用于历史恢复出的当前槽
  `Frame`；联动组在快照/重放后已恢复为共享对象，笔触会同步到组员）。
- 撤销/重做先回到最近快照（JSON 或 ArrayBuffer，均含联动表），再顺序重放
  后续 REPLAY 状态；像素、联动组与选中帧/图层一起恢复。`HistoryService`
  额外在“前进且恰好落在自带快照的检查点（如第 50 条自动快照）”时恢复该检查点
  记录的选中下标，避免 `setPiskel` 把选择重置到 `(0,0)`。
- 线性历史、`SNAPSHOT_PERIOD = 50`、MAX_SAVED_STATES 等既有行为不变。

## 6. 编辑器界面入口

原有帧列表（左侧胶片）、绘图画布、图层列表与保存入口保持不变。新增触发点：

1. **胶片每个时间槽悬停时的顶部中间 `Link+` 按钮**
   （`data-tile-action="linkedclone"`，样式类
   `linked-duplicate-frame-action`）：对该槽执行联动复制，新槽插在其后并被选中。
2. **胶片列表顶部工具条的 `Linked duplicate` 按钮**
   （`data-tile-action="linkedclone-current"`，位于
   `src/templates/frames-list.html` 的 `#linked-cels-toolbar`）：
   对当前选中帧执行联动复制。
3. **属于联动组的槽上持续显示的底部中间 `Unlink` 按钮**
   （`data-tile-action="unlinkcel"`，样式类 `unlink-cel-action`）：
   先选中该槽，再调用 `unlinkCurrentCel()` 把它拆成独立 cel；
   非联动槽上该按钮隐藏。
4. **胶片顶部工具条的 `Unlink cel` 按钮**
   （`data-tile-action="unlink-current"`）：对当前图层/当前选中槽执行解除。
5. 联动组成员的胶片缩略图带蓝色描边与 🔗 小标记
   （`.linked-cel-tile` / `.linked-cel-mark`），悬停提示列出同组槽号。

普通右下角复制按钮（`icon-frame-duplicate-white`，`duplicate-frame-action`）
仍是普通独立复制；右上角删除、左下角拖拽排序、加号新建帧均不变。
`.piskel` 保存/加载仍走 `Serializer`/`Deserializer`（见
`controller/settings/SaveController.js` 与 `service/ImportService.js`），
联动关系随文件往返。

## 7. Node 验证

```bash
node task_support/run.cjs baseline   # 原有复制/绘画/PNG 往返/历史行为
node task_support/run.cjs target      # baseline + test/linked-cels.cjs + examples/linked-cels.cjs
```

`test/linked-cels.cjs` 的四个 group：`edit`（绘画/缓存一致性）、
`structure`（移动、删除组员、复制图层、跨层不串组）、
`roundtrip`（JSON 与 ArrayBuffer 两种格式 + 旧文件 + 加载隔离）、
`history`（普通 replay 与跨越 50 条自动快照的撤销/重做）。
`examples/linked-cels.cjs` 用真实公开控制器演示题述两层过程并打印每步槽像素
与联动下标。
