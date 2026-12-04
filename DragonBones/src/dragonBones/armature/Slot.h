/**
 * The MIT License (MIT)
 *
 * Copyright (c) 2012-2018 DragonBones team and other contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 * 
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 * 
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef DRAGONBONES_SLOT_H
#define DRAGONBONES_SLOT_H

#include "TransformObject.h"

#include "../geom/ColorTransform.h"
#include "../model/ArmatureData.h"

DRAGONBONES_NAMESPACE_BEGIN

/**
 * - One render branch of a slot during an explicit display dissolve.
 * The runtime evaluates the branch geometry in armature (skeleton) space and
 * hands the adapter a self-owned copy of the vertices and triangle indices;
 * the arrays never alias the per-frame deform buffers.
 * @version DragonBones 5.6 (task extension: display dissolve)
 * @language en_US
 */
/**
 * - 插槽在显式换装渐隐过程中的一个绘制分支。
 * 运行时在骨架坐标系内完成分支几何求值，交给适配器的顶点与三角形索引均为
 * 分支自有的拷贝，不会借用下一帧会被改写的形变缓冲。
 * @version DragonBones 5.6（任务扩展：换装渐隐）
 * @language zh_CN
 */
struct SlotRenderBranch
{
    /**
     * - The original DisplayData identity of this branch (shared ArmatureData cache).
     */
    const DisplayData* displayData;
    /**
     * - Current branch weight/alpha in [0, 1]; the adapter multiplies the branch color by it.
     */
    float alpha;
    /**
     * - Display type of the branch (Image or Mesh in this task scope).
     */
    DisplayType displayType;
    /**
     * - Associated texture data, may be nullptr for a textureless mesh.
     */
    const TextureData* texture;
    /**
     * - Armature-space vertex positions as interleaved x/y pairs, owned by the branch.
     * For a mesh this is one position per mesh vertex; for an image it is the four quad corners.
     */
    std::vector<float> vertices;
    /**
     * - Triangle vertex indices into {@link #vertices}, three ints per triangle.
     */
    std::vector<int> triangles;
    /**
     * - Authored UV coordinates as interleaved u/v pairs in texture data space (optional).
     */
    std::vector<float> uvs;

    SlotRenderBranch() :
        displayData(nullptr),
        alpha(1.0f),
        displayType(DisplayType::Image),
        texture(nullptr)
    {}
};

/**
 * - The slot attached to the armature, controls the display status and properties of the display object.
 * A bone can contain multiple slots.
 * A slot can contain multiple display objects, displaying only one of the display objects at a time,
 * but you can toggle the display object into frame animation while the animation is playing.
 * The display object can be a normal texture, or it can be a display of a child armature, a grid display object,
 * and a custom other display object.
 * @see dragonBones.Armature
 * @see dragonBones.Bone
 * @see dragonBones.SlotData
 * @version DragonBones 3.0
 * @language en_US
 */
/**
 * - 插槽附着在骨骼上，控制显示对象的显示状态和属性。
 * 一个骨骼上可以包含多个插槽。
 * 一个插槽中可以包含多个显示对象，同一时间只能显示其中的一个显示对象，但可以在动画播放的过程中切换显示对象实现帧动画。
 * 显示对象可以是普通的图片纹理，也可以是子骨架的显示容器，网格显示对象，还可以是自定义的其他显示对象。
 * @see dragonBones.Armature
 * @see dragonBones.Bone
 * @see dragonBones.SlotData
 * @version DragonBones 3.0
 * @language zh_CN
 */
class Slot : public TransformObject
{
public:
    /**
     * - Displays the animated state or mixed group name controlled by the object, set to null to be controlled by all animation states.
     * @default null
     * @see dragonBones.AnimationState#displayControl
     * @see dragonBones.AnimationState#name
     * @see dragonBones.AnimationState#group
     * @version DragonBones 4.5
     * @language en_US
     */
    /**
     * - 显示对象受到控制的动画状态或混合组名称，设置为 null 则表示受所有的动画状态控制。
     * @default null
     * @see dragonBones.AnimationState#displayControl
     * @see dragonBones.AnimationState#name
     * @see dragonBones.AnimationState#group
     * @version DragonBones 4.5
     * @language zh_CN
     */
    std::string displayController;

public:
    /**
     * @internal
     */
    bool _colorDirty;
    BlendMode _blendMode;
    /**
     * @internal
     */
    int _zOrder;
    /**
     * @internal
     */
    float _pivotX;
    /**
     * @internal
     */
    float _pivotY;

    /**
     * @internal
     */
    ColorTransform _colorTransform;
    /**
     * @internal
     */
    const SlotData* _slotData;
    /**
     * @internal
     */
    DisplayData* _displayData;
    /**
     * @internal
     */
    DeformVertices* _deformVertices;
    void* _rawDisplay;
    void* _meshDisplay;
    /**
     * @internal
     */
    std::vector<int>* _cachedFrameIndices;

protected:
    bool _displayDirty;
    bool _zOrderDirty;
    bool _visibleDirty;
    bool _blendModeDirty;
    bool _transformDirty;
    bool _visible;
    int _displayIndex;
    int _animationDisplayIndex;
    int _cachedFrameIndex;
    Matrix _localMatrix;
    std::vector<DisplayData*> _displayDatas;
    std::vector<std::pair<void*, DisplayType>> _displayList;
    const std::vector<DisplayData*>* _rawDisplayDatas;
    BoundingBoxData* _boundingBoxData;
    TextureData* _textureData;
    void* _display;
    Armature* _childArmature;
    /**
     * @private
     */
    Bone* _parent;

public:
    Slot() :
        _deformVertices(nullptr),
        _rawDisplay(nullptr),
        _meshDisplay(nullptr),
        _dissolveOrderSeed(0)
    {}
    virtual ~Slot() {};

protected:
    virtual void _onClear() override;

    virtual void _initDisplay(void* value, bool isRetain) = 0;
    virtual void _disposeDisplay(void* value, bool isRelease) = 0;
    virtual void _onUpdateDisplay() = 0;
    virtual void _addDisplay() = 0;
    virtual void _replaceDisplay(void* value, bool isArmatureDisplay) = 0;
    virtual void _removeDisplay() = 0;
    virtual void _updateZOrder() = 0;
    virtual void _updateFrame() = 0;
    virtual void _updateMesh() = 0;
    virtual void _updateTransform() = 0;
    virtual void _identityTransform() = 0;
    /**
     * - Support default skin data.
     */
    DisplayData* _getDefaultRawDisplayData(unsigned displayIndex) const;
    void _updateDisplay();
    void _updateDisplayData();
    void _updateGlobalTransformMatrix(bool isCache);

public:
    /**
     * @internal
     */
    virtual void _updateVisible() = 0;
    virtual void _updateBlendMode() = 0;
    virtual void _updateColor() = 0;

public:
    /**
     * @internal
     */
    bool _setDisplayIndex(int value, bool isAnimation = false);
    /**
     * @internal
     */
    bool _setZorder(int value);
    /**
     * @internal
     */
    bool _setColor(const ColorTransform& value);
    /**
     * @internal
     */
    bool _setDisplayList(const std::vector<std::pair<void*, DisplayType>>& value);

public:
    /**
     * @internal
     */
    void init(const SlotData* slotData, Armature* armatureValue, void* rawDisplay, void* meshDisplay);
    /**
     * @internal
     */
    void update(int cacheFrameIndex);
    /**
     * @internal - Advance the explicit display-dissolve weights with the raw
     * Armature::advanceTime argument (not scaled by Animation.timeScale).
     */
    void _advanceDissolve(float passedTime);
    /**
     * @private
     */
    void updateTransformAndMatrix();
    /**
     * @private
     */
    void replaceDisplayData(DisplayData* displayData, int displayIndex);
    /**
     * - Check whether a specific point is inside a custom bounding box in the slot.
     * The coordinate system of the point is the inner coordinate system of the armature.
     * Custom bounding boxes need to be customized in Dragonbones Pro.
     * @param x - The horizontal coordinate of the point.
     * @param y - The vertical coordinate of the point.
     * @version DragonBones 5.0
     * @language en_US
     */
    /**
     * - 检查特定点是否在插槽的自定义边界框内。
     * 点的坐标系为骨架内坐标系。
     * 自定义边界框需要在 DragonBones Pro 中自定义。
     * @param x - 点的水平坐标。
     * @param y - 点的垂直坐标。
     * @version DragonBones 5.0
     * @language zh_CN
     */
    bool containsPoint(float x, float y);
    /**
     * - Check whether a specific segment intersects a custom bounding box for the slot.
     * The coordinate system of the segment and intersection is the inner coordinate system of the armature.
     * Custom bounding boxes need to be customized in Dragonbones Pro.
     * @param xA - The horizontal coordinate of the beginning of the segment.
     * @param yA - The vertical coordinate of the beginning of the segment.
     * @param xB - The horizontal coordinate of the end point of the segment.
     * @param yB - The vertical coordinate of the end point of the segment.
     * @param intersectionPointA - The first intersection at which a line segment intersects the bounding box from the beginning to the end. (If not set, the intersection point will not calculated)
     * @param intersectionPointB - The first intersection at which a line segment intersects the bounding box from the end to the beginning. (If not set, the intersection point will not calculated)
     * @param normalRadians - The normal radians of the tangent of the intersection boundary box. [x: Normal radian of the first intersection tangent, y: Normal radian of the second intersection tangent] (If not set, the normal will not calculated)
     * @returns Intersection situation. [1: Disjoint and segments within the bounding box, 0: Disjoint, 1: Intersecting and having a nodal point and ending in the bounding box, 2: Intersecting and having a nodal point and starting at the bounding box, 3: Intersecting and having two intersections, N: Intersecting and having N intersections]
     * @version DragonBones 5.0
     * @language en_US
     */
    /**
     * - 检查特定线段是否与插槽的自定义边界框相交。
     * 线段和交点的坐标系均为骨架内坐标系。
     * 自定义边界框需要在 DragonBones Pro 中自定义。
     * @param xA - 线段起点的水平坐标。
     * @param yA - 线段起点的垂直坐标。
     * @param xB - 线段终点的水平坐标。
     * @param yB - 线段终点的垂直坐标。
     * @param intersectionPointA - 线段从起点到终点与边界框相交的第一个交点。 （如果未设置，则不计算交点）
     * @param intersectionPointB - 线段从终点到起点与边界框相交的第一个交点。 （如果未设置，则不计算交点）
     * @param normalRadians - 交点边界框切线的法线弧度。 [x: 第一个交点切线的法线弧度, y: 第二个交点切线的法线弧度] （如果未设置，则不计算法线）
     * @returns 相交的情况。 [-1: 不相交且线段在包围盒内, 0: 不相交, 1: 相交且有一个交点且终点在包围盒内, 2: 相交且有一个交点且起点在包围盒内, 3: 相交且有两个交点, N: 相交且有 N 个交点]
     * @version DragonBones 5.0
     * @language zh_CN
     */
    int intersectsSegment(
        float xA, float yA, float xB, float yB,
        Point* intersectionPointA = nullptr,
        Point* intersectionPointB = nullptr,
        Point* normalRadians = nullptr
    );
    /**
     * - Forces the slot to update the state of the display object in the next frame.
     * @version DragonBones 4.5
     * @language en_US
     */
    /**
     * - 强制插槽在下一帧更新显示对象的状态。
     * @version DragonBones 4.5
     * @language zh_CN
     */
    inline void invalidUpdate()
    {
        _displayDirty = true;
        _transformDirty = true;
    }
    /**
     * - The visible of slot's display object.
     * @default true
     * @version DragonBones 5.6
     * @language en_US
     */
    /**
     * - 插槽的显示对象的可见。
     * @default true
     * @version DragonBones 5.6
     * @language zh_CN
     */
    inline bool getVisible() const
    {
        return _visible;
    }
    void setVisible(bool value);
    /**
     * - The index of the display object displayed in the display list.
     * @example
     * TypeScript style, for reference only.
     * <pre>
     *     let slot = armature.getSlot("weapon");
     *     slot.displayIndex = 3;
     *     slot.displayController = "none";
     * </pre>
     * @version DragonBones 4.5
     * @language en_US
     */
    /**
     * - 此时显示的显示对象在显示列表中的索引。
     * @example
     * TypeScript 风格，仅供参考。
     * <pre>
     *     let slot = armature.getSlot("weapon");
     *     slot.displayIndex = 3;
     *     slot.displayController = "none";
     * </pre>
     * @version DragonBones 4.5
     * @language zh_CN
     */
    inline int getDisplayIndex() const
    {
        return _displayIndex;
    }
    void setDisplayIndex(int value);

    /**
     * - Start an explicit cross-dissolve from the currently visible branch weights to the
     * given display index over `seconds` seconds.
     * The slot's displayIndex points at `index` immediately on success; the target keeps
     * receiving its own FFD timeline updates, while branches that leave keep a snapshot of
     * their local deform and are re-skinned against the current bones every frame.
     * `index == -1` selects the transparent target (no draw item).
     * Time is counted from the non-negative argument of Armature::advanceTime and is not
     * affected by Animation.timeScale.
     * @param index - Display index in the slot display list, or -1 for transparent.
     * @param seconds - Linear transition duration in seconds; 0 swaps immediately.
     * @returns True when the request is valid and the transition was (re)started.
     * @version DragonBones 5.6 (task extension: display dissolve)
     * @language en_US
     */
    /**
     * - 从当前可见的分支权重开始，在 `seconds` 秒内线性过渡到指定显示索引。
     * 成功后插槽的 displayIndex 立即指向目标，目标继续接收属于它的 FFD 时间线；
     * 离开的分支保存切换瞬间的局部形变快照，之后不再追随 FFD，但每帧仍按当前
     * 骨骼重新蒙皮。`index == -1` 表示透明目标，不产生绘制项。
     * 过渡时间按 Armature::advanceTime 的非负实参累计，不受 Animation.timeScale 影响。
     * @param index - 插槽显示列表中的索引，-1 表示透明。
     * @param seconds - 线性过渡时长（秒），0 表示立即换装。
     * @returns 请求合法且过渡已（重新）启动时返回 true。
     * @version DragonBones 5.6（任务扩展：换装渐隐）
     * @language zh_CN
     */
    bool transitionToDisplay(int index, float seconds);

    /**
     * - Collect the render branches this slot currently wants drawn, in first-add order.
     * Each branch owns its armature-space vertices and triangle indices; the call does not
     * advance the animation. On failure `out` is left untouched.
     * @param out - Receives the branches (cleared on success).
     * @returns False when the slot is disposed/unavailable; otherwise true (possibly empty).
     * @version DragonBones 5.6 (task extension: display dissolve)
     * @language en_US
     */
    /**
     * - 收集该插槽当前需要绘制的分支，按首次加入顺序输出。
     * 每个分支持有自有的骨架空间顶点与三角形索引；本调用不推进动画。
     * 失败时不修改 out。
     * @param out - 接收分支（成功时先清空）。
     * @returns 插槽已释放/不可用时返回 false；否则返回 true（可能为空）。
     * @version DragonBones 5.6（任务扩展：换装渐隐）
     * @language zh_CN
     */
    bool getRenderBranches(std::vector<SlotRenderBranch>& out) const;

    /**
     * - The slot name.
     * @see dragonBones.SlotData#name
     * @version DragonBones 3.0
     * @language en_US
     */
    /**
     * - 插槽名称。
     * @see dragonBones.SlotData#name
     * @version DragonBones 3.0
     * @language zh_CN
     */
    inline const std::string& getName() const
    {
        return _slotData->name;
    }
    /**
     * - Contains a display list of display objects or child armatures.
     * @version DragonBones 3.0
     * @language en_US
     */
    /**
     * - 包含显示对象或子骨架的显示列表。
     * @version DragonBones 3.0
     * @language zh_CN
     */
    inline std::vector<std::pair<void*, DisplayType>> getDisplayList() const
    {
        return _displayList;
    }
    void setDisplayList(const std::vector<std::pair<void*, DisplayType>>& value);
    /**
     * @private
     */
    inline const std::vector<DisplayData*>* getRawDisplayDatas() const 
    {
        return _rawDisplayDatas;
    }
    void setRawDisplayDatas(const std::vector<DisplayData*>* value);
    /**
     * - The slot data.
     * @see dragonBones.SlotData
     * @version DragonBones 4.5
     * @language en_US
     */
    /**
     * - 插槽数据。
     * @see dragonBones.SlotData
     * @version DragonBones 4.5
     * @language zh_CN
     */
    const SlotData* getSlotData() const
    {
        return _slotData;
    }
    /**
     * - The custom bounding box data for the slot at current time.
     * @version DragonBones 5.0
     * @language en_US
     */
    /**
     * - 插槽此时的自定义包围盒数据。
     * @version DragonBones 5.0
     * @language zh_CN
     */
    inline BoundingBoxData* getBoundingBoxData() const
    {
        return _boundingBoxData;
    }
    /**
     * @private
     */
    inline void* getRawDisplay() const
    {
        return _rawDisplay;
    }
    /**
     * @private
     */
    inline void* getMeshDisplay() const
    {
        return _meshDisplay;
    }
    /**
     * - The display object that the slot displays at this time.
     * @example
     * TypeScript style, for reference only.
     * <pre>
     *     let slot = armature.getSlot("text");
     *     slot.display = new yourEngine.TextField();
     * </pre>
     * @version DragonBones 3.0
     * @language en_US
     */
    /**
     * - 插槽此时显示的显示对象。
     * @example
     * TypeScript 风格，仅供参考。
     * <pre>
     *     let slot = armature.getSlot("text");
     *     slot.display = new yourEngine.TextField();
     * </pre>
     * @version DragonBones 3.0
     * @language zh_CN
     */
    inline void* getDisplay() const
    {
        return _display;
    }
    /**
     * - Deprecated, please refer to {@link #display}.
     * @deprecated
     * @language en_US
     */
    /**
     * - 已废弃，请参考 {@link #display}。
     * @deprecated
     * @language zh_CN
     */
    void setDisplay(void* value, DisplayType displayType);
    /**
     * - The child armature that the slot displayed at current time.
     * @example
     * TypeScript style, for reference only.
     * <pre>
     *     let slot = armature.getSlot("weapon");
     * let prevChildArmature = slot.childArmature;
     * if (prevChildArmature) {
     * prevChildArmature.dispose();
     *     }
     *     slot.childArmature = factory.buildArmature("weapon_blabla", "weapon_blabla_project");
     * </pre>
     * @version DragonBones 3.0
     * @language en_US
     */
    /**
     * - 插槽此时显示的子骨架。
     * 注意，被替换的对象或子骨架并不会被回收，根据语言和引擎的不同，需要额外处理。
     * @example
     * TypeScript 风格，仅供参考。
     * <pre>
     *     let slot = armature.getSlot("weapon");
     * let prevChildArmature = slot.childArmature;
     * if (prevChildArmature) {
     * prevChildArmature.dispose();
     *     }
     *     slot.childArmature = factory.buildArmature("weapon_blabla", "weapon_blabla_project");
     * </pre>
     * @version DragonBones 3.0
     * @language zh_CN
     */
    inline Armature* getChildArmature() const
    {
        return _childArmature;
    }
    void setChildArmature(Armature* value);
    /**
     * - The parent bone to which it belongs.
     * @version DragonBones 3.0
     * @language en_US
     */
    /**
     * - 所属的父骨骼。
     * @version DragonBones 3.0
     * @language zh_CN
     */
    inline Bone* getParent() const
    {
        return _parent;
    }

private:
    /**
     * @internal - One tracked dissolve branch. Identity is the original DisplayData
     * owned by the shared ArmatureData cache.
     */
    struct DissolveBranch
    {
        DisplayData* displayData;
        int displayIndex;
        float alpha;
        int addOrder;
        bool frozen;
        // Owned copy of the runtime deform buffer at the moment the branch left the
        // active display (per-vertex pairs for unskinned meshes, per-influence pairs
        // for skinned meshes). Empty while the branch follows the live FFD timeline.
        std::vector<float> deformSnapshot;
        // Image quad descriptor captured with the existing pivot convention.
        float pivotX;
        float pivotY;
        float quadWidth;
        float quadHeight;

        DissolveBranch() :
            displayData(nullptr),
            displayIndex(-1),
            alpha(0.0f),
            addOrder(0),
            frozen(false),
            pivotX(0.0f),
            pivotY(0.0f),
            quadWidth(0.0f),
            quadHeight(0.0f)
        {}
    };

    /**
     * @internal - The active linear transition. Start weights are captured per branch
     * identity at every transitionToDisplay call so re-calls restart from the weights
     * currently visible.
     */
    struct DissolveTransition
    {
        bool active;
        int targetIndex;
        DisplayData* targetData; // nullptr means the transparent index -1 target.
        float duration;
        float elapsed;
        std::vector<std::pair<DisplayData*, float>> fromWeights;

        DissolveTransition() :
            active(false),
            targetIndex(-1),
            targetData(nullptr),
            duration(0.0f),
            elapsed(0.0f)
        {}
    };

    std::vector<DissolveBranch> _dissolveBranches;
    DissolveTransition _dissolve;
    int _dissolveOrderSeed;

    DissolveBranch* _findDissolveBranch(DisplayData* displayData);
    DisplayData* _resolveDissolveDisplay(int index) const;
    int _dissolveDisplayCount() const;
    bool _isDissolveSupported(const DisplayData* displayData) const;
    void _resetDissolveState();
    void _captureImageDescriptor(DissolveBranch& branch) const;
    void _snapshotLiveDeform(DissolveBranch& branch);
    void _settleDissolve();
    Matrix _branchArmatureMatrix(const DissolveBranch& branch) const;
    bool _evaluateDissolveBranch(const DissolveBranch& branch, SlotRenderBranch& out) const;
    bool _evaluateImageBranch(const DissolveBranch& branch, SlotRenderBranch& out) const;
    bool _evaluateMeshBranch(const DissolveBranch& branch, SlotRenderBranch& out) const;
};

DRAGONBONES_NAMESPACE_END
#endif // DRAGONBONES_SLOT_H
