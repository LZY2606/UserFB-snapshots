#include "task_support/headless.h"
#include <cassert>
#include <cmath>
#include <fstream>
#include <sstream>
#include <iostream>
int main(){
 std::ifstream in("task_support/rig.json");std::stringstream str;str<<in.rdbuf();assert(!str.str().empty());
 HeadlessFactory f;assert(f.parseDragonBonesData(str.str().c_str()));auto a=f.buildArmature("rig");assert(a);auto other=f.buildArmature("rig");assert(other);
 auto s=static_cast<RecordedSlot*>(a->getSlot("coat"));assert(s && s->_deformVertices && s->_deformVertices->verticesData->weight);assert(s->_deformVertices->verticesData->weight->count==6);
 assert(a->getAnimation()->play("move"));a->advanceTime(.25f);other->advanceTime(0);
 auto hand=a->getBone("hand");assert(std::fabs(hand->globalTransformMatrix.tx-6)<1e-5);assert(std::fabs(other->getBone("hand")->globalTransformMatrix.tx-2)<1e-5);
 assert(s->meshes>0 && s->lastDeform.size()==12);assert(std::fabs(s->lastDeform[0]-1)<1e-5);auto old=s->_deformVertices->verticesData;auto values=s->lastDeform;
 std::cout<<"ANIMATION hand_x="<<hand->globalTransformMatrix.tx<<" deform0="<<s->lastDeform[0]<<" influences="<<s->_deformVertices->verticesData->weight->count<<"\n";
 s->setDisplayIndex(1);a->advanceTime(0);assert(s->getDisplayIndex()==1);assert(s->_deformVertices->verticesData!=old);assert(s->_deformVertices->vertices.size()==8);assert(s->frames>=2);assert(other->getSlot("coat")->getDisplayIndex()==0);
 for(float v:s->_deformVertices->vertices)assert(v==0);assert(values[0]==1);
 std::cout<<"DISPLAY_SWAP index=1 deform_size="<<s->_deformVertices->vertices.size()<<" frame_callbacks="<<s->frames<<"\n";
 a->dispose();other->dispose();f.runtime.advanceTime(0);std::cout<<"BASELINE_COMPLETE\n";
}
