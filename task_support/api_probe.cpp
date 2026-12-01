#include <opentimelineio/switchStack.h>
#include <opentimelineio/track.h>
#include <opentimelineio/clip.h>
#include <iostream>
namespace o=opentimelineio::OPENTIMELINEIO_VERSION_NS;
int main(){
 o::ErrorStatus e;
 o::SerializableObject::Retainer<o::SwitchStack> stack(new o::SwitchStack);
 auto a=new o::Track("A");auto b=new o::Track("B");
 auto r=o::TimeRange(o::RationalTime(100,24),o::RationalTime(8,24));
 a->append_child(new o::Clip("A",nullptr,r),&e);b->append_child(new o::Clip("B",nullptr,r),&e);
 stack->append_child(a,&e);stack->append_child(b,&e);
 if(o::is_error(e)||!stack->set_switches({{o::RationalTime(0,24),0}},&e)||o::is_error(e))return 2;
 if(stack->active_child_at_time(o::RationalTime(2,24),&e)!=a||o::is_error(e))return 3;
 if(stack->switches().size()!=1||stack->duration(&e)!=o::RationalTime(8,24))return 4;
 std::cout<<"SWITCH_API_BOUND_OK\n";
}
