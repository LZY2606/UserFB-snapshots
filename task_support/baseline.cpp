#include <opentimelineio/clip.h>
#include <opentimelineio/track.h>
#include <opentimelineio/stack.h>
#include <opentimelineio/gap.h>
#include <opentimelineio/stackAlgorithm.h>
#include <opentimelineio/trackAlgorithm.h>
#include <iostream>
namespace o=opentimelineio::OPENTIMELINEIO_VERSION_NS;
using o::RationalTime;using o::TimeRange;
#define CHECK(x) do { if(!(x)){std::cerr<<"BASELINE_FAIL line="<<__LINE__<<"\n";return 1;} }while(0)
int main(){
 o::ErrorStatus e;
 auto r=[](double a,double n){return TimeRange(RationalTime(a,24),RationalTime(n,24));};
 o::SerializableObject::Retainer<o::Stack> scene(new o::Stack("cameras"));
 auto a=new o::Track("A"); a->append_child(new o::Clip("A",nullptr,r(100,12)),&e);
 auto b=new o::Track("B"); b->append_child(new o::Clip("B",nullptr,r(200,8)),&e);
 scene->append_child(a,&e);scene->append_child(b,&e);CHECK(!o::is_error(e));
 o::SerializableObject::Retainer<o::Track> flat(o::flatten_stack(scene,&e));
 CHECK(flat&&!o::is_error(e));CHECK(flat->duration(&e)==RationalTime(12,24));CHECK(flat->children().size()==2);
 auto first=dynamic_cast<o::Clip*>(flat->children()[0].value);auto last=dynamic_cast<o::Clip*>(flat->children()[1].value);
 CHECK(first&&last);CHECK(first->name()=="B"&&first->source_range()->start_time()==RationalTime(200,24));
 CHECK(last->name()=="A"&&last->source_range()->start_time()==RationalTime(108,24));
 o::SerializableObject::Retainer<o::Track> parent(new o::Track);
 parent->append_child(scene,&e);
 o::SerializableObject::Retainer<o::Track> cut(o::track_trimmed_to_range(parent,r(3,8),&e));CHECK(cut&&!o::is_error(e));
 auto child=dynamic_cast<o::Stack*>(cut->children()[0].value);CHECK(child);CHECK(child->source_range()==r(3,8));
 auto text=cut->to_json_string(&e);CHECK(!o::is_error(e));
 o::SerializableObject::Retainer<o::SerializableObject> back(o::SerializableObject::from_json_string(text,&e));CHECK(back&&!o::is_error(e));
 std::cout<<"OTIO_SWITCH_START_OK priority=B:200+8,A:108+4 duration=12 trim=3+8 json=ok\n";
}
