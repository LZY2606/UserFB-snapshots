#include "Slot.h"
#include "../model/DragonBonesData.h"
#include "../model/UserData.h"
#include "../model/SkinData.h"
#include "../model/DisplayData.h"
#include "../model/BoundingBoxData.h"
#include "../model/TextureAtlasData.h"
#include "Armature.h"
#include "Bone.h"
#include "DeformVertices.h"
#include "../animation/Animation.h"
#include "../event/EventObject.h"

DRAGONBONES_NAMESPACE_BEGIN

void Slot::_onClear()
{
    TransformObject::_onClear();

    std::vector<std::pair<void*, DisplayType>> disposeDisplayList;
    for (const auto& pair : this->_displayList)
    {
        if (
            pair.first != nullptr && pair.first != _rawDisplay && pair.first != _meshDisplay &&
            std::find(disposeDisplayList.cbegin(), disposeDisplayList.cend(), pair) == disposeDisplayList.cend()
        )
        {
            disposeDisplayList.push_back(pair);
        }
    }

    for (const auto& pair : disposeDisplayList)
    {
        if (pair.second == DisplayType::Armature)
        {
            static_cast<Armature*>(pair.first)->returnToPool();
        }
        else
        {
            _disposeDisplay(pair.first, true);
        }
    }

    if (_deformVertices != nullptr)
    {
        _deformVertices->returnToPool();
    }

    if (_meshDisplay && _meshDisplay != _rawDisplay) 
    {
        _disposeDisplay(_meshDisplay, false);
    }

    if (_rawDisplay) {
        _disposeDisplay(_rawDisplay, false);
    }

    displayController = "";

    _displayDirty = false;
    _zOrderDirty = false;
    _blendModeDirty = false;
    _colorDirty = false;
    _transformDirty = false;
    _visible = true;
    _blendMode = BlendMode::Normal;
    _displayIndex = -1;
    _animationDisplayIndex = -1;
    _zOrder = 0;
    _cachedFrameIndex = -1;
    _pivotX = 0.0f;
    _pivotY = 0.0f;
    _localMatrix.identity();
    _colorTransform.identity();
    _displayList.clear();
    _displayDatas.clear();
    _slotData = nullptr;
    _rawDisplayDatas = nullptr; //
    _displayData = nullptr;
    _boundingBoxData = nullptr;
    _textureData = nullptr;
    _deformVertices = nullptr;
    _rawDisplay = nullptr;
    _meshDisplay = nullptr;
    _display = nullptr;
    _childArmature = nullptr;
    _parent = nullptr;
    _cachedFrameIndices = nullptr;

    // Clear explicit display-dissolve branch state so pooled slots are reused cleanly.
    _dissolveBranches.clear();
    _dissolve.fromWeights.clear();
    _dissolve.active = false;
    _dissolve.targetIndex = -1;
    _dissolve.targetData = nullptr;
    _dissolve.duration = 0.0f;
    _dissolve.elapsed = 0.0f;
    _dissolveOrderSeed = 0;
}

DisplayData* Slot::_getDefaultRawDisplayData(unsigned displayIndex) const
{
    const auto defaultSkin = _armature->_armatureData->defaultSkin;
    if (defaultSkin != nullptr) 
    {
        const auto defaultRawDisplayDatas = defaultSkin->getDisplays(_slotData->name);
        if (defaultRawDisplayDatas != nullptr) 
        {
            return displayIndex < defaultRawDisplayDatas->size() ? (*defaultRawDisplayDatas)[displayIndex] : nullptr;
        }
    }

    return nullptr;
}

void Slot::_updateDisplayData()
{
    const auto prevDisplayData = _displayData;
    const auto prevVerticesData = _deformVertices != nullptr ? _deformVertices->verticesData : nullptr;
    const auto prevTextureData = _textureData;

    DisplayData* rawDisplayData = nullptr;
    VerticesData* currentVerticesData = nullptr;

    _displayData = nullptr;
    _boundingBoxData = nullptr;
    _textureData = nullptr;

    if (_displayIndex >= 0)
    {
        if (_rawDisplayDatas != nullptr) 
        {
            rawDisplayData = (unsigned)_displayIndex < _rawDisplayDatas->size() ? (*_rawDisplayDatas)[_displayIndex] : nullptr;
        }

        if (rawDisplayData == nullptr)
        {
            rawDisplayData = _getDefaultRawDisplayData(_displayIndex);
        }

        if ((unsigned)_displayIndex < _displayDatas.size())
        {
            _displayData = _displayDatas[_displayIndex];
        }
    }

    // Update texture and mesh data.
    if (_displayData != nullptr)
    {
        if (_displayData->type == DisplayType::Mesh) 
        {
            currentVerticesData = &static_cast<MeshDisplayData*>(_displayData)->vertices;
        }
        else if (_displayData->type == DisplayType::Path) 
        {
            // TODO
        }
        else if (rawDisplayData != nullptr) 
        {
            if (rawDisplayData->type == DisplayType::Mesh) 
            {
                currentVerticesData = &static_cast<MeshDisplayData*>(rawDisplayData)->vertices;
            }
            else if (rawDisplayData->type == DisplayType::Path) 
            {
                // TODO
            }
        }

        if (_displayData->type == DisplayType::BoundingBox) 
        {
            _boundingBoxData = static_cast<BoundingBoxDisplayData*>(_displayData)->boundingBox;
        }
        else if (rawDisplayData != nullptr) 
        {
            if (rawDisplayData->type == DisplayType::BoundingBox) 
            {
                _boundingBoxData = static_cast<BoundingBoxDisplayData*>(rawDisplayData)->boundingBox;
            }
        }

        if (_displayData->type == DisplayType::Image) 
        {
            _textureData = static_cast<ImageDisplayData*>(_displayData)->texture;
        }
        else if (_displayData->type == DisplayType::Mesh) 
        {
            _textureData = static_cast<MeshDisplayData*>(_displayData)->texture;
        }
    }

    // Update bounding box data.
    if (_displayData != nullptr && _displayData->type == DisplayType::BoundingBox)
    {
        _boundingBoxData = static_cast<BoundingBoxDisplayData*>(_displayData)->boundingBox;
    }
    else if (rawDisplayData != nullptr && rawDisplayData->type == DisplayType::BoundingBox)
    {
        _boundingBoxData = static_cast<BoundingBoxDisplayData*>(rawDisplayData)->boundingBox;
    }
    else
    {
        _boundingBoxData = nullptr;
    }

    if (_displayData != prevDisplayData || currentVerticesData != prevVerticesData || _textureData != prevTextureData)
    {
        if (currentVerticesData == nullptr && _textureData != nullptr)
        {
            const auto imageDisplayData = static_cast<ImageDisplayData*>(_displayData);
            const auto scale = _textureData->parent->scale * _armature->_armatureData->scale;
            const auto frame = _textureData->frame;

            _pivotX = imageDisplayData->pivot.x;
            _pivotY = imageDisplayData->pivot.y;

            const auto& rect = frame != nullptr ? *frame : _textureData->region;
            float width = rect.width;
            float height = rect.height;

            if (_textureData->rotated && frame == nullptr) 
            {
                width = rect.height;
                height = rect.width;
            }

            _pivotX *= width * scale;
            _pivotY *= height * scale;

            if (frame != nullptr)
            {
                _pivotX += frame->x * scale;
                _pivotY += frame->y * scale;
            }

            // Update replace pivot.
            if (_displayData != nullptr && rawDisplayData != nullptr && _displayData != rawDisplayData)
            {
                rawDisplayData->transform.toMatrix(_helpMatrix);
                _helpMatrix.invert();
                _helpMatrix.transformPoint(0.0f, 0.0f, _helpPoint);
                _pivotX -= _helpPoint.x;
                _pivotY -= _helpPoint.y;

                _displayData->transform.toMatrix(_helpMatrix);
                _helpMatrix.invert();
                _helpMatrix.transformPoint(0.0f, 0.0f, _helpPoint);
                _pivotX += _helpPoint.x;
                _pivotY += _helpPoint.y;
            }

            if (!DragonBones::yDown)
            {
                _pivotY = (_textureData->rotated ? _textureData->region.width : _textureData->region.height) * scale - _pivotY;
            }
        }
        else
        {
            _pivotX = 0.0f;
            _pivotY = 0.0f;
        }

        // Update original transform.
        if (rawDisplayData != nullptr)
        {
            origin = &rawDisplayData->transform;
        }
        else if (_displayData != nullptr)
        {
            origin = &_displayData->transform;
        }
        else
        {
            origin = nullptr;
        }

        // Update vertices.
        if (currentVerticesData != prevVerticesData) 
        {
            if (_deformVertices == nullptr)
            {
                _deformVertices = BaseObject::borrowObject<DeformVertices>();
            }

            _deformVertices->init(currentVerticesData, _armature);
        }
        else if (_deformVertices != nullptr && _textureData != prevTextureData) // Update mesh after update frame.
        { 
            _deformVertices->verticesDirty = true;
        }

        _displayDirty = true;
        _transformDirty = true;
    }
}

void Slot::_updateDisplay()
{
    const auto prevDisplay = _display != nullptr ? _display : _rawDisplay;
    const auto prevChildArmature = _childArmature;

    // Update display and child armature.
    if (_displayIndex >= 0 && (std::size_t)_displayIndex < _displayList.size())
    {
        const auto& displayPair = _displayList[_displayIndex];
        _display = displayPair.first;
        if (_display != nullptr && displayPair.second == DisplayType::Armature)
        {
            _childArmature = static_cast<Armature*>(displayPair.first);
            _display = _childArmature->getDisplay();
        }
        else
        {
            _childArmature = nullptr;
        }
    }
    else
    {
        _display = nullptr;
        _childArmature = nullptr;
    }

    const auto currentDisplay = _display != nullptr ? _display : _rawDisplay;
    if (currentDisplay != prevDisplay)
    {
        _onUpdateDisplay();
        _replaceDisplay(prevDisplay, prevChildArmature != nullptr);

        _transformDirty = true;
        _visibleDirty = true;
        _blendModeDirty = true;
        _colorDirty = true;
    }

    // Update frame.
    if (currentDisplay == _rawDisplay || currentDisplay == _meshDisplay)
    {
        _updateFrame();
    }

    // Update child armature.
    if (_childArmature != prevChildArmature)
    {
        if (prevChildArmature != nullptr)
        {
            prevChildArmature->_parent = nullptr; // Update child armature parent.
            prevChildArmature->setClock(nullptr);
            if (prevChildArmature->inheritAnimation)
            {
                prevChildArmature->getAnimation()->reset();
            }
        }

        if (_childArmature != nullptr)
        {
            _childArmature->_parent = this; // Update child armature parent.
            _childArmature->setClock(_armature->getClock());
            if (_childArmature->inheritAnimation) // Set child armature cache frameRate.
            {
                if (_childArmature->getCacheFrameRate() == 0)
                {
                    const auto chacheFrameRate = this->_armature->getCacheFrameRate();
                    if (chacheFrameRate != 0)
                    {
                        _childArmature->setCacheFrameRate(chacheFrameRate);
                    }
                }

                // Child armature action.
                std::vector<ActionData*>* actions = nullptr;
                if (_displayData != nullptr && _displayData->type == DisplayType::Armature) 
                {
                    actions = &(static_cast<ArmatureDisplayData*>(_displayData)->actions);
                }
                else if(_displayIndex >= 0 && _rawDisplayDatas != nullptr)
                {
                    auto rawDisplayData = (unsigned)_displayIndex < _rawDisplayDatas->size() ? (*_rawDisplayDatas)[_displayIndex] : nullptr;

                    if (rawDisplayData == nullptr)
                    {
                        rawDisplayData = _getDefaultRawDisplayData(_displayIndex);
                    }

                    if (rawDisplayData != nullptr && rawDisplayData->type == DisplayType::Armature) 
                    {
                        actions = &(static_cast<ArmatureDisplayData*>(rawDisplayData)->actions);
                    }
                }

                if (actions != nullptr && !actions->empty())
                {
                    for (const auto action : *actions)
                    {
                        const auto eventObject = BaseObject::borrowObject<EventObject>();
                        EventObject::actionDataToInstance(action, eventObject, _armature);
                        eventObject->slot = this;
                        _armature->_bufferAction(eventObject, false);
                    }
                }
                else
                {
                    _childArmature->getAnimation()->play();
                }
            }
        }
    }
}

void Slot::_updateGlobalTransformMatrix(bool isCache)
{
    const auto& parentMatrix = _parent->globalTransformMatrix;
    globalTransformMatrix = _localMatrix; // Copy.
    globalTransformMatrix.concat(parentMatrix);

    if (isCache)
    {
        global.fromMatrix(globalTransformMatrix);
    }
    else
    {
        _globalDirty = true;
    }
}

bool Slot::_setDisplayIndex(int value, bool isAnimation)
{
    if (isAnimation)
    {
        if (_animationDisplayIndex == value)
        {
            return false;
        }

        _animationDisplayIndex = value;
    }

    if (isAnimation && _dissolve.active)
    {
        // An explicit transition owns this slot's display index for its duration;
        // animation display-index timelines must not redirect the slot mid-dissolve.
        // The transition itself calls this with isAnimation=false and always commits.
        return false;
    }

    if (_displayIndex == value)
    {
        return false;
    }

    _displayIndex = value;
    _displayDirty = true;

    _updateDisplayData();

    if (isAnimation)
    {
        // An animation display frame takes over outside an active dissolve; drop
        // managed branches so getRenderBranches synthesizes the new current display.
        _resetDissolveState();
    }

    return _displayDirty;
}

bool Slot::_setZorder(int value)
{
    if (_zOrder == value)
    {
        //return false;
    }

    _zOrder = value;
    _zOrderDirty = true;

    return _zOrderDirty;
}

bool Slot::_setColor(const ColorTransform& value)
{
    _colorTransform = value; // copy
    _colorDirty = true;

    return true;
}

bool Slot::_setDisplayList(const std::vector<std::pair<void*, DisplayType>>& value)
{
    if (!value.empty())
    {
        if (_displayList.size() != value.size())
        {
            _displayList.resize(value.size());
        }

        for (std::size_t i = 0, l = value.size(); i < l; ++i)
        {
            const auto& eachPair = value[i];
            if (
                eachPair.first != nullptr && eachPair.first != _rawDisplay && eachPair.first != _meshDisplay &&
                eachPair.second != DisplayType::Armature && 
                std::find(_displayList.cbegin(), _displayList.cend(), eachPair) == _displayList.cend()
            )
            {
                _initDisplay(eachPair.first, true);
            }

            _displayList[i].first = eachPair.first;
            _displayList[i].second = eachPair.second;
        }
    }
    else if (!_displayList.empty())
    {
        _displayList.clear();
        // Clearing the display list invalidates every tracked dissolve branch.
        _resetDissolveState();
    }

    if (_displayIndex >= 0 && (std::size_t)_displayIndex < _displayList.size())
    {
        _displayDirty = _display != _displayList[_displayIndex].first;
    }
    else
    {
        _displayDirty = _display != nullptr;
    }

    _updateDisplayData();

    return _displayDirty;
}

void Slot::init(const SlotData* slotData, Armature* armatureValue, void* rawDisplay, void* meshDisplay)
{
    if (_slotData != nullptr)
    {
        return;
    }

    _slotData = slotData;
    //
    _visibleDirty = true;
    _blendModeDirty = true;
    _colorDirty = true;
    _blendMode = _slotData->blendMode;
    _zOrder = _slotData->zOrder;
    _colorTransform = *(_slotData->color);
    _rawDisplay = rawDisplay;
    _meshDisplay = meshDisplay;
    //
    _armature = armatureValue;
    //
    const auto slotParent = _armature->getBone(_slotData->parent->name);
    if (slotParent != nullptr) 
    {
        _parent = slotParent;
    }
    else 
    {
        // Never;
    }

    _armature->_addSlot(this);
    //
    _initDisplay(_rawDisplay, false);
    if (_rawDisplay != _meshDisplay) 
    {
        _initDisplay(_meshDisplay, false);
    }

    _onUpdateDisplay();
    _addDisplay();
}

void Slot::update(int cacheFrameIndex)
{
    if (_displayDirty)
    {
        _displayDirty = false;
        _updateDisplay();

        // TODO remove slot offset.
        if (_transformDirty) // Update local matrix. (Only updated when both display and transform are dirty.)
        {
            if (origin != nullptr) 
            {
                global = *origin; // Copy.
                global.add(offset).toMatrix(_localMatrix);
            }
            else 
            {
                global = offset; // Copy.
                global.toMatrix(_localMatrix);
            }
        }
    }

    if (_zOrderDirty) 
    {
        _zOrderDirty = false;
        _updateZOrder();
    }

    if (cacheFrameIndex >= 0 && _cachedFrameIndices != nullptr)
    {
        const auto cachedFrameIndex = (*_cachedFrameIndices)[cacheFrameIndex];
        if (cachedFrameIndex >= 0 && _cachedFrameIndex == cachedFrameIndex) // Same cache.
        {
            _transformDirty = false;
        }
        else if (cachedFrameIndex >= 0) // Has been Cached.
        {
            _transformDirty = true;
            _cachedFrameIndex = cachedFrameIndex;
        }
        else if (_transformDirty || _parent->_childrenTransformDirty) // Dirty.
        {
            _transformDirty = true;
            _cachedFrameIndex = -1;
        }
        else if (_cachedFrameIndex >= 0) // Same cache, but not set index yet.
        {
            _transformDirty = false;
            (*_cachedFrameIndices)[cacheFrameIndex] = _cachedFrameIndex;
        }
        else // Dirty.
        {
            _transformDirty = true;
            _cachedFrameIndex = -1;
        }
    }
    else if (_transformDirty || this->_parent->_childrenTransformDirty)
    {
        cacheFrameIndex = -1;
        _transformDirty = true;
        _cachedFrameIndex = -1;
    }

    if (_display == nullptr)
    {
        return;
    }

    if (_visibleDirty)
    {
        _visibleDirty = false;
        _updateVisible();
    }

    if (_blendModeDirty)
    {
        _blendModeDirty = false;
        _updateBlendMode();
    }

    if (_colorDirty)
    {
        _colorDirty = false;
        _updateColor();
    }

    if (_deformVertices != nullptr && _deformVertices->verticesData != nullptr && _display == _meshDisplay)
    {
        const auto isSkinned = _deformVertices->verticesData->weight != nullptr;

        if (
            _deformVertices->verticesDirty ||
            (isSkinned && _deformVertices->isBonesUpdate())
        )
        {
            _deformVertices->verticesDirty = false;
            _updateMesh();
        }

        if (isSkinned) // Compatible.
        {
            return;
        }
    }

    if (_transformDirty)
    {
        _transformDirty = false;

        if (_cachedFrameIndex < 0)
        {
            const auto isCache = cacheFrameIndex >= 0;
            _updateGlobalTransformMatrix(isCache);

            if (isCache && _cachedFrameIndices != nullptr)
            {
                _cachedFrameIndex = (*_cachedFrameIndices)[cacheFrameIndex] = _armature->_armatureData->setCacheFrame(globalTransformMatrix, global);
            }
        }
        else
        {
            _armature->_armatureData->getCacheFrame(globalTransformMatrix, global, _cachedFrameIndex);
        }

        _updateTransform();
    }
}

void Slot::updateTransformAndMatrix()
{
    if (_transformDirty)
    {
        _transformDirty = false;
        _updateGlobalTransformMatrix(false);
    }
}

void Slot::replaceDisplayData(DisplayData *displayData, int displayIndex)
{
    if (displayIndex < 0) 
    {
        if (_displayIndex < 0) 
        {
            displayIndex = 0;
        }
        else 
        {
            displayIndex = _displayIndex;
        }
    }

    if (_displayDatas.size() <= (unsigned)displayIndex) {
        _displayDatas.resize(displayIndex + 1, nullptr);
    }

    _displayDatas[displayIndex] = displayData;
}

bool Slot::containsPoint(float x, float y)
{
    if (_boundingBoxData == nullptr) 
    {
        return false;
    }

    updateTransformAndMatrix();

    _helpMatrix = globalTransformMatrix; // Copy.
    _helpMatrix.invert();
    _helpMatrix.transformPoint(x, y, _helpPoint);

    return _boundingBoxData->containsPoint(_helpPoint.x, _helpPoint.y);
}

int Slot::intersectsSegment(
    float xA, float yA, float xB, float yB,
    Point* intersectionPointA,
    Point* intersectionPointB,
    Point* normalRadians
)
{
    if (_boundingBoxData == nullptr) 
    {
        return 0;
    }

    updateTransformAndMatrix();
    _helpMatrix = globalTransformMatrix;
    _helpMatrix.invert();
    _helpMatrix.transformPoint(xA, yA, _helpPoint);
    xA = _helpPoint.x;
    yA = _helpPoint.y;
    _helpMatrix.transformPoint(xB, yB, _helpPoint);
    xB = _helpPoint.x;
    yB = _helpPoint.y;

    const auto intersectionCount = _boundingBoxData->intersectsSegment(xA, yA, xB, yB, intersectionPointA, intersectionPointB, normalRadians);
    if (intersectionCount > 0)
    {
        if (intersectionCount == 1 || intersectionCount == 2) 
        {
            if (intersectionPointA != nullptr) 
            {
                globalTransformMatrix.transformPoint(intersectionPointA->x, intersectionPointA->y, *intersectionPointA);
                if (intersectionPointB != nullptr) 
                {
                    intersectionPointB->x = intersectionPointA->x;
                    intersectionPointB->y = intersectionPointA->y;
                }
            }
            else if (intersectionPointB != nullptr) 
            {
                globalTransformMatrix.transformPoint(intersectionPointB->x, intersectionPointB->y, *intersectionPointB);
            }
        }
        else 
        {
            if (intersectionPointA != nullptr) 
            {
                globalTransformMatrix.transformPoint(intersectionPointA->x, intersectionPointA->y, *intersectionPointA);
            }

            if (intersectionPointB != nullptr) 
            {
                globalTransformMatrix.transformPoint(intersectionPointB->x, intersectionPointB->y, *intersectionPointB);
            }
        }

        if (normalRadians != nullptr)
        {
            globalTransformMatrix.transformPoint(cos(normalRadians->x), sin(normalRadians->x), _helpPoint, true);
            normalRadians->x = atan2(_helpPoint.y, _helpPoint.x);

            globalTransformMatrix.transformPoint(cos(normalRadians->y), sin(normalRadians->y), _helpPoint, true);
            normalRadians->y = atan2(_helpPoint.y, _helpPoint.x);
        }
    }

    return intersectionCount;
}

void Slot::setVisible(bool value)
{
    if (_visible == value) 
    {
        return;
    }

    _visible = value;
    _updateVisible();
}

void Slot::setDisplayIndex(int value)
{
    if (_setDisplayIndex(value))
    {
        // The legacy direct swap takes over the slot; drop explicit dissolve branches
        // so getRenderBranches reports the new current display.
        _resetDissolveState();
        update(-1);
    }
}

//TODO lsc check
void Slot::setDisplayList(const std::vector<std::pair<void*, DisplayType>>& value)
{
    const auto backupDisplayList = _displayList; // copy
    auto disposeDisplayList = backupDisplayList; // copy
    disposeDisplayList.clear();

    if (_setDisplayList(value))
    {
        update(-1);
    }

    for (const auto& pair : backupDisplayList)
    {
        if (
            pair.first != nullptr && pair.first != _rawDisplay && pair.first != _meshDisplay &&
            std::find(_displayList.cbegin(), _displayList.cend(), pair) == _displayList.cend() &&
            std::find(disposeDisplayList.cbegin(), disposeDisplayList.cend(), pair) == disposeDisplayList.cend()
        )
        {
            disposeDisplayList.push_back(pair);
        }
    }

    for (const auto& pair : disposeDisplayList)
    {
        if (pair.second == DisplayType::Armature)
        {
            static_cast<Armature*>(pair.first)->returnToPool();
        }
        else
        {
            _disposeDisplay(pair.first, true);
        }
    }
}

void Slot::setRawDisplayDatas(const std::vector<DisplayData*>* value)
{
    if (_rawDisplayDatas == value)
    {
        return;
    }

    _displayDirty = true;
    _rawDisplayDatas = value;

    if (_rawDisplayDatas != nullptr)
    {
        _displayDatas.resize(_rawDisplayDatas->size());

        for (std::size_t i = 0, l = _displayDatas.size(); i < l; ++i)
        {
            auto rawDisplayData = (*_rawDisplayDatas)[i];

            if (rawDisplayData == nullptr)
            {
                rawDisplayData = _getDefaultRawDisplayData(i);
            }

            _displayDatas[i] = rawDisplayData;
        }
    }
    else 
    {
        _displayDatas.clear();
    }
}

void Slot::setDisplay(void* value, DisplayType displayType)
{
    if (_display == value)
    {
        return;
    }

    const auto displayListLength = _displayList.size();
    if (_displayIndex < 0 && displayListLength == 0)  // Emprty
    {
        _displayIndex = 0;
    }

    if (_displayIndex < 0)
    {
        return;
    }
    else
    {
        auto relpaceDisplayList = _displayList; // copy
        if (displayListLength <= (std::size_t)_displayIndex)
        {
            relpaceDisplayList.resize(_displayIndex + 1);
        }

        relpaceDisplayList[_displayIndex].first = value;
        relpaceDisplayList[_displayIndex].second = displayType;

        setDisplayList(relpaceDisplayList);
    }
}

void Slot::setChildArmature(Armature* value)
{
    if (_childArmature == value)
    {
        return;
    }

    setDisplay(value, DisplayType::Armature);
}

// ---------------------------------------------------------------------------
// Explicit display dissolve (task extension)
//
// A slot keeps an ordered list of DissolveBranch records keyed by the original
// DisplayData identity. transitionToDisplay restarts a linear weight ramp from
// the weights currently visible; _advanceDissolve (driven by
// Armature::advanceTime with the raw argument) interpolates the captured start
// weights toward {target: 1, others: 0}. Branches that leave freeze a copy of
// the runtime FFD/deform buffer and are re-skinned against the current bones on
// every evaluation; the active target keeps consuming the live FFD buffer.
// ---------------------------------------------------------------------------

int Slot::_dissolveDisplayCount() const
{
    int count = 0;

    if (_rawDisplayDatas != nullptr)
    {
        count = (int)_rawDisplayDatas->size();
    }

    if ((int)_displayDatas.size() > count)
    {
        count = (int)_displayDatas.size();
    }

    if ((int)_displayList.size() > count)
    {
        count = (int)_displayList.size();
    }

    return count;
}

DisplayData* Slot::_resolveDissolveDisplay(int index) const
{
    if (index < 0)
    {
        return nullptr;
    }

    DisplayData* rawDisplayData = nullptr;

    if (_rawDisplayDatas != nullptr && (std::size_t)index < _rawDisplayDatas->size())
    {
        rawDisplayData = (*_rawDisplayDatas)[index];
    }

    if (rawDisplayData == nullptr)
    {
        rawDisplayData = _getDefaultRawDisplayData(index);
    }

    // Mirror Slot::_updateDisplayData: the per-slot effective display data
    // (which may be a replaced display) wins over the raw skin data.
    if ((std::size_t)index < _displayDatas.size() && _displayDatas[index] != nullptr)
    {
        return _displayDatas[index];
    }

    return rawDisplayData;
}

bool Slot::_isDissolveSupported(const DisplayData* displayData) const
{
    if (displayData == nullptr)
    {
        return false;
    }

    if (displayData->type == DisplayType::Image)
    {
        // An image branch needs a real TextureData to derive its quad size/pivot.
        return static_cast<const ImageDisplayData*>(displayData)->texture != nullptr;
    }

    if (displayData->type == DisplayType::Mesh)
    {
        // Both weighted (skinned) and unweighted meshes are evaluated in the runtime.
        return true;
    }

    // childArmature, path, mask and bounding-box displays are out of scope.
    return false;
}

Slot::DissolveBranch* Slot::_findDissolveBranch(DisplayData* displayData)
{
    for (auto& branch : _dissolveBranches)
    {
        if (branch.displayData == displayData)
        {
            return &branch;
        }
    }

    return nullptr;
}

void Slot::_resetDissolveState()
{
    _dissolveBranches.clear();
    _dissolve.fromWeights.clear();
    _dissolve.active = false;
    _dissolve.targetIndex = -1;
    _dissolve.targetData = nullptr;
    _dissolve.duration = 0.0f;
    _dissolve.elapsed = 0.0f;
    _dissolveOrderSeed = 0;
}

void Slot::_captureImageDescriptor(DissolveBranch& branch) const
{
    const auto imageDisplayData = static_cast<ImageDisplayData*>(branch.displayData);
    const TextureData* textureData = imageDisplayData->texture;

    if (textureData == nullptr || _armature == nullptr || _armature->_armatureData == nullptr)
    {
        branch.pivotX = 0.0f;
        branch.pivotY = 0.0f;
        branch.quadWidth = 0.0f;
        branch.quadHeight = 0.0f;
        return;
    }

    // Same pivot/size convention as Slot::_updateDisplayData for images.
    const float atlasScale = textureData->parent != nullptr ? textureData->parent->scale : 1.0f;
    const float scale = atlasScale * _armature->_armatureData->scale;
    const Rectangle* frame = textureData->frame;
    const Rectangle& rect = frame != nullptr ? *frame : textureData->region;

    float width = rect.width;
    float height = rect.height;

    if (textureData->rotated && frame == nullptr)
    {
        width = rect.height;
        height = rect.width;
    }

    float pivotX = imageDisplayData->pivot.x * width * scale;
    float pivotY = imageDisplayData->pivot.y * height * scale;

    if (frame != nullptr)
    {
        pivotX += frame->x * scale;
        pivotY += frame->y * scale;
    }

    if (!DragonBones::yDown)
    {
        pivotY = (textureData->rotated ? textureData->region.width : textureData->region.height) * scale - pivotY;
    }

    branch.pivotX = pivotX;
    branch.pivotY = pivotY;
    branch.quadWidth = width;
    branch.quadHeight = height;
}

void Slot::_snapshotLiveDeform(DissolveBranch& branch)
{
    if (_deformVertices == nullptr || _deformVertices->verticesData == nullptr)
    {
        return;
    }

    if (branch.displayData->type != DisplayType::Mesh)
    {
        return;
    }

    const auto& meshVertices = static_cast<MeshDisplayData*>(branch.displayData)->vertices;
    if (_deformVertices->verticesData != &meshVertices)
    {
        return;
    }

    // Owned copy of the local deform buffer at the switch instant. The branch
    // keeps this snapshot afterwards and never reads the live FFD buffer again.
    branch.deformSnapshot = _deformVertices->vertices;
    branch.frozen = true;
}

void Slot::_settleDissolve()
{
    for (auto& branch : _dissolveBranches)
    {
        branch.alpha = (branch.displayData == _dissolve.targetData) ? 1.0f : 0.0f;
    }

    // Delete zero-weight branches (transparent target never creates one).
    _dissolveBranches.erase(
        std::remove_if(
            _dissolveBranches.begin(),
            _dissolveBranches.end(),
            [](const DissolveBranch& branch) { return branch.alpha <= 0.0f; }
        ),
        _dissolveBranches.end()
    );

    // Surviving branches are the live target and follow FFD again.
    for (auto& branch : _dissolveBranches)
    {
        branch.frozen = false;
        branch.deformSnapshot.clear();
    }

    _dissolve.active = false;
    _dissolve.targetIndex = -1;
    _dissolve.targetData = nullptr;
    _dissolve.duration = 0.0f;
    _dissolve.elapsed = 0.0f;
    _dissolve.fromWeights.clear();
}

bool Slot::transitionToDisplay(int index, float seconds)
{
    // Validation first: any failure leaves displayIndex, branches and progress untouched.
    if (!std::isfinite(seconds) || seconds < 0.0f)
    {
        return false;
    }

    DisplayData* targetData = nullptr;

    if (index != -1)
    {
        if (index < 0 || index >= _dissolveDisplayCount())
        {
            return false;
        }

        targetData = _resolveDissolveDisplay(index);

        if (!_isDissolveSupported(targetData))
        {
            return false;
        }
    }

    // First explicit transition on this slot: seed the currently visible display
    // as the first branch with weight 1, preserving first-add ordering.
    if (_dissolveBranches.empty())
    {
        DisplayData* currentData = _displayData;

        if (currentData != nullptr && _isDissolveSupported(currentData))
        {
            DissolveBranch seed;
            seed.displayData = currentData;
            seed.displayIndex = _displayIndex;
            seed.alpha = 1.0f;
            seed.addOrder = _dissolveOrderSeed++;

            if (currentData->type == DisplayType::Image)
            {
                _captureImageDescriptor(seed);
            }

            _dissolveBranches.push_back(seed);
        }
    }

    // The branch that owns the live deform buffer and is not the new target freezes
    // its local deformation at this instant (before the display rebinds the buffer).
    if (targetData != _displayData)
    {
        for (auto& branch : _dissolveBranches)
        {
            if (branch.displayData == _displayData)
            {
                _snapshotLiveDeform(branch);
                break;
            }
        }
    }

    // Merge the target by DisplayData identity: re-selecting an existing branch
    // reuses it (and its current alpha) instead of creating a duplicate.
    if (targetData != nullptr)
    {
        DissolveBranch* targetBranch = _findDissolveBranch(targetData);

        if (targetBranch == nullptr)
        {
            DissolveBranch branch;
            branch.displayData = targetData;
            branch.displayIndex = index;
            branch.alpha = 0.0f; // New target joins from zero weight.
            branch.addOrder = _dissolveOrderSeed++;

            if (targetData->type == DisplayType::Image)
            {
                _captureImageDescriptor(branch);
            }

            _dissolveBranches.push_back(branch);
        }
        else
        {
            // Re-selected identity becomes live again and resumes current FFD sampling;
            // the old snapshot has served its purpose for the previous ramp.
            targetBranch->displayIndex = index;
            targetBranch->frozen = false;
            targetBranch->deformSnapshot.clear();

            if (targetData->type == DisplayType::Image)
            {
                _captureImageDescriptor(*targetBranch);
            }
        }
    }

    // The runtime display index points at the target immediately; the normal
    // display/deform binding (and the target's own FFD timeline) stays intact.
    _setDisplayIndex(index);

    // Restart the ramp from the weights visible at this call. Interpolation is
    // between these captured start weights and the fixed destination weights, so
    // big steps and equivalent small steps produce identical weights.
    _dissolve.active = true;
    _dissolve.targetIndex = index;
    _dissolve.targetData = targetData;
    _dissolve.duration = seconds;
    _dissolve.elapsed = 0.0f;
    _dissolve.fromWeights.clear();
    _dissolve.fromWeights.reserve(_dissolveBranches.size());

    for (const auto& branch : _dissolveBranches)
    {
        _dissolve.fromWeights.push_back(std::make_pair(branch.displayData, branch.alpha));
    }

    if (seconds == 0.0f)
    {
        // Immediate swap: final weights and pruning happen right away.
        _settleDissolve();
    }

    return true;
}

void Slot::_advanceDissolve(float passedTime)
{
    if (!_dissolve.active)
    {
        return;
    }

    // Only the non-negative real Armature::advanceTime argument counts; NaN and
    // negative arguments refresh pose without consuming transition time.
    float dt = passedTime;
    if (!std::isfinite(dt) || dt < 0.0f)
    {
        dt = 0.0f;
    }

    _dissolve.elapsed += dt;

    if (_dissolve.duration <= 0.0f || _dissolve.elapsed >= _dissolve.duration)
    {
        _settleDissolve();
        return;
    }

    const float progress = _dissolve.elapsed / _dissolve.duration;

    for (auto& branch : _dissolveBranches)
    {
        float fromWeight = 0.0f;

        for (const auto& start : _dissolve.fromWeights)
        {
            if (start.first == branch.displayData)
            {
                fromWeight = start.second;
                break;
            }
        }

        const float toWeight = (branch.displayData == _dissolve.targetData) ? 1.0f : 0.0f;
        branch.alpha = fromWeight + (toWeight - fromWeight) * progress;
    }
}

bool Slot::getRenderBranches(std::vector<SlotRenderBranch>& out) const
{
    if (_slotData == nullptr || _armature == nullptr || _armature->_armatureData == nullptr)
    {
        // Disposed/pooled slot: do not touch out.
        return false;
    }

    std::vector<SlotRenderBranch> result;

    if (!_dissolveBranches.empty())
    {
        result.reserve(_dissolveBranches.size());

        for (const auto& branch : _dissolveBranches)
        {
            SlotRenderBranch renderBranch;

            if (_evaluateDissolveBranch(branch, renderBranch))
            {
                result.push_back(std::move(renderBranch));
            }
        }
    }
    else if (_displayData != nullptr && _isDissolveSupported(_displayData))
    {
        // No explicit transition yet: hand the adapter the current display as a
        // single fully-opaque branch evaluated with the live pose/FFD state.
        DissolveBranch current;
        current.displayData = _displayData;
        current.displayIndex = _displayIndex;
        current.alpha = 1.0f;
        current.frozen = false;

        if (_displayData->type == DisplayType::Image)
        {
            _captureImageDescriptor(current);
        }

        SlotRenderBranch renderBranch;

        if (_evaluateDissolveBranch(current, renderBranch))
        {
            result.push_back(std::move(renderBranch));
        }
    }

    // Commit only after all evaluation succeeded.
    out.swap(result);
    return true;
}

bool Slot::_evaluateDissolveBranch(const DissolveBranch& branch, SlotRenderBranch& out) const
{
    if (branch.displayData == nullptr)
    {
        return false;
    }

    out.displayData = branch.displayData;
    out.alpha = branch.alpha;
    out.displayType = branch.displayData->type;
    out.texture = nullptr;

    if (branch.displayData->type == DisplayType::Image)
    {
        return _evaluateImageBranch(branch, out);
    }

    if (branch.displayData->type == DisplayType::Mesh)
    {
        return _evaluateMeshBranch(branch, out);
    }

    return false;
}

Matrix Slot::_branchArmatureMatrix(const DissolveBranch& branch) const
{
    // Build the branch's armature-space matrix from its own DisplayData transform
    // and the slot offset, mirroring Slot::update's local-matrix construction,
    // then concatenate the (always freshly updated) parent bone matrix. This keeps
    // outgoing image/unskinned branches correct even when Slot::update returns
    // early before refreshing globalTransformMatrix (for example with
    // displayIndex == -1 while a transparent transition is running).
    Transform localTransform = branch.displayData->transform;
    localTransform.add(offset);

    Matrix result;
    localTransform.toMatrix(result);

    if (_parent != nullptr)
    {
        result.concat(_parent->globalTransformMatrix);
    }

    return result;
}

bool Slot::_evaluateImageBranch(const DissolveBranch& branch, SlotRenderBranch& out) const
{
    const auto imageDisplayData = static_cast<const ImageDisplayData*>(branch.displayData);
    const TextureData* textureData = imageDisplayData->texture;
    out.texture = textureData;

    const float width = branch.quadWidth;
    const float height = branch.quadHeight;

    // Four corners in the same order as the upstream SFML reference:
    // 0:(0,0) 1:(0,h) 2:(w,0) 3:(w,h). The pivot convention is applied by
    // mapping (corner - pivot) through the slot armature-space matrix, which is
    // equivalent to the adapter subtracting M*pivot from the matrix translation.
    const float cornerX[4] = { 0.0f, 0.0f, width, width };
    const float cornerY[4] = { 0.0f, height, 0.0f, height };

    out.vertices.resize(8);
    Point point;
    const Matrix branchMatrix = _branchArmatureMatrix(branch);

    for (int i = 0; i < 4; ++i)
    {
        branchMatrix.transformPoint(
            cornerX[i] - branch.pivotX,
            cornerY[i] - branch.pivotY,
            point
        );
        out.vertices[i * 2] = point.x;
        out.vertices[i * 2 + 1] = point.y;
    }

    // Two triangles covering the quad, matching the 4-vertex strip ordering.
    out.triangles.assign({ 0, 1, 2, 1, 2, 3 });

    if (textureData != nullptr && !textureData->rotated)
    {
        const Rectangle& region = textureData->region;
        out.uvs.assign({
            region.x, region.y,
            region.x, region.y + region.height,
            region.x + region.width, region.y,
            region.x + region.width, region.y + region.height
        });
    }

    return true;
}

bool Slot::_evaluateMeshBranch(const DissolveBranch& branch, SlotRenderBranch& out) const
{
    const auto meshDisplayData = static_cast<const MeshDisplayData*>(branch.displayData);
    const VerticesData* verticesData = &meshDisplayData->vertices;
    out.texture = meshDisplayData->texture;

    const DragonBonesData* dragonBonesData = verticesData->data;

    if (dragonBonesData == nullptr || dragonBonesData->intArray == nullptr || dragonBonesData->floatArray == nullptr)
    {
        return false;
    }

    const int16_t* intArray = dragonBonesData->intArray;
    const float* floatArray = dragonBonesData->floatArray;

    const unsigned vertexCount = (unsigned)intArray[verticesData->offset + (unsigned)BinaryOffset::MeshVertexCount];
    const unsigned triangleCount = (unsigned)intArray[verticesData->offset + (unsigned)BinaryOffset::MeshTriangleCount];
    int vertexOffset = (int)intArray[verticesData->offset + (unsigned)BinaryOffset::MeshFloatOffset];

    if (vertexOffset < 0)
    {
        vertexOffset += 65536;
    }

    // Owned triangle index copy (different meshes have different topologies).
    out.triangles.resize((std::size_t)triangleCount * 3);

    for (unsigned i = 0; i < triangleCount * 3; ++i)
    {
        out.triangles[i] = (int)intArray[verticesData->offset + (unsigned)BinaryOffset::MeshVertexIndices + i];
    }

    out.vertices.assign((std::size_t)vertexCount * 2, 0.0f);

    // Deform source: the frozen snapshot for leaving branches, otherwise the
    // live FFD buffer currently bound to this mesh. The snapshot layout matches
    // the runtime buffer convention (per-vertex pairs or per-influence pairs).
    const std::vector<float>* deformVertices = nullptr;

    if (branch.frozen)
    {
        deformVertices = &branch.deformSnapshot;
    }
    else if (_deformVertices != nullptr && _deformVertices->verticesData == verticesData)
    {
        deformVertices = &_deformVertices->vertices;
    }

    const bool hasDeform = deformVertices != nullptr && !deformVertices->empty();
    const float scale = _armature->_armatureData->scale;
    const WeightData* weightData = verticesData->weight;

    if (weightData != nullptr)
    {
        // Weighted (skinned) mesh: identical formula to the upstream reference
        // skinning, evaluated in armature space from the current bone matrices.
        int weightFloatOffset = (int)intArray[weightData->offset + (unsigned)BinaryOffset::WeigthFloatOffset];

        if (weightFloatOffset < 0)
        {
            weightFloatOffset += 65536;
        }

        std::vector<Bone*> bones;
        bones.reserve(weightData->bones.size());

        for (const BoneData* boneData : weightData->bones)
        {
            bones.push_back(boneData != nullptr ? _armature->getBone(boneData->name) : nullptr);
        }

        std::size_t deformIndex = 0;
        unsigned intIndex = weightData->offset + (unsigned)BinaryOffset::WeigthBoneIndices + (unsigned)weightData->bones.size();
        unsigned floatIndex = (unsigned)weightFloatOffset;

        for (unsigned i = 0; i < vertexCount; ++i)
        {
            const unsigned boneCount = (unsigned)intArray[intIndex++];
            float xG = 0.0f;
            float yG = 0.0f;

            for (unsigned j = 0; j < boneCount; ++j)
            {
                const unsigned boneIndex = (unsigned)intArray[intIndex++];
                Bone* bone = boneIndex < bones.size() ? bones[boneIndex] : nullptr;

                const float weight = floatArray[floatIndex++];
                float xLocal = floatArray[floatIndex++] * scale;
                float yLocal = floatArray[floatIndex++] * scale;

                if (hasDeform)
                {
                    xLocal += (*deformVertices)[deformIndex++];
                    yLocal += (*deformVertices)[deformIndex++];
                }

                if (bone != nullptr)
                {
                    const Matrix& matrix = bone->globalTransformMatrix;
                    xG += (matrix.a * xLocal + matrix.c * yLocal + matrix.tx) * weight;
                    yG += (matrix.b * xLocal + matrix.d * yLocal + matrix.ty) * weight;
                }
            }

            out.vertices[(std::size_t)i * 2] = xG;
            out.vertices[(std::size_t)i * 2 + 1] = yG;
        }
    }
    else
    {
        // Unweighted mesh: base vertices (+ local FFD) in mesh local space, then
        // the branch's slot armature-space matrix (mesh pivot is zero by runtime
        // convention).
        const Matrix branchMatrix = _branchArmatureMatrix(branch);

        for (unsigned i = 0; i < vertexCount * 2; i += 2)
        {
            float xLocal = floatArray[vertexOffset + i] * scale;
            float yLocal = floatArray[vertexOffset + i + 1] * scale;

            if (hasDeform)
            {
                xLocal += (*deformVertices)[i];
                yLocal += (*deformVertices)[i + 1];
            }

            Point point;
            branchMatrix.transformPoint(xLocal, yLocal, point);
            out.vertices[i] = point.x;
            out.vertices[i + 1] = point.y;
        }
    }

    // Owned UV copy for the adapter.
    const unsigned uvOffset = (unsigned)vertexOffset + vertexCount * 2;
    out.uvs.resize((std::size_t)vertexCount * 2);

    for (unsigned i = 0; i < vertexCount * 2; ++i)
    {
        out.uvs[i] = floatArray[uvOffset + i];
    }

    return true;
}

DRAGONBONES_NAMESPACE_END
