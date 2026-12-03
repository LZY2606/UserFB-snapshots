#pragma once
#include "DragonBones/src/dragonBones/DragonBonesHeaders.h"
#include <vector>
using namespace dragonBones;
struct Recorder : IArmatureProxy {
 Armature* a=nullptr; int updates=0;
 void dbInit(Armature* p) override {a=p;} void dbClear() override {a=nullptr;}
 void dbUpdate() override {++updates;} void dispose(bool) override {if(a)a->dispose();}
 Armature* getArmature() const override {return a;} Animation* getAnimation() const override {return a?a->getAnimation():nullptr;}
 bool hasDBEventListener(const std::string&) const override{return false;}
 void dispatchDBEvent(const std::string&,EventObject*) override{}
 void addDBEventListener(const std::string&,const std::function<void(EventObject*)>&) override{}
 void removeDBEventListener(const std::string&,const std::function<void(EventObject*)>&) override{}
};
class RecordedSlot : public Slot {
 BIND_CLASS_TYPE(RecordedSlot)
 public:
 int frames=0,meshes=0,transforms=0;std::vector<float> lastDeform;
 RecordedSlot(){_onClear();} ~RecordedSlot() override{_onClear();}
 protected:
 void _initDisplay(void*,bool) override{} void _disposeDisplay(void*,bool) override{}
 void _onUpdateDisplay() override{} void _addDisplay() override{}
 void _replaceDisplay(void*,bool) override{} void _removeDisplay() override{}
 void _updateZOrder() override{} void _updateFrame() override{++frames;}
 void _updateMesh() override{++meshes;lastDeform=_deformVertices->vertices;}
 void _updateTransform() override{++transforms;} void _identityTransform() override{}
 public:
 void _updateVisible() override{} void _updateBlendMode() override{} void _updateColor() override{}
};
class MemoryTexture : public TextureData { BIND_CLASS_TYPE_A(MemoryTexture); };
class MemoryAtlas : public TextureAtlasData {
 BIND_CLASS_TYPE_A(MemoryAtlas);
 public: TextureData* createTexture() const override {return BaseObject::borrowObject<MemoryTexture>();}
};
class HeadlessFactory : public BaseFactory {
 public:
 mutable Recorder events; DragonBones runtime;
 mutable std::vector<Recorder*> proxies;
 HeadlessFactory():runtime(&events){_dragonBones=&runtime;}
 ~HeadlessFactory() override {for(auto p:proxies)delete p;}
 protected:
 TextureAtlasData* _buildTextureAtlasData(TextureAtlasData* p,void*) const override{return p?p:BaseObject::borrowObject<MemoryAtlas>();}
 Armature* _buildArmature(const BuildArmaturePackage& p) const override {
  auto a=BaseObject::borrowObject<Armature>();auto r=new Recorder;proxies.push_back(r);a->init(p.armature,r,r,const_cast<DragonBones*>(&runtime));return a;
 }
 Slot* _buildSlot(const BuildArmaturePackage&,const SlotData* p,Armature* a) const override {
  auto s=BaseObject::borrowObject<RecordedSlot>();s->init(p,a,s,s);return s;
 }
};
