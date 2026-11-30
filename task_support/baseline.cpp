#include "ISound.h"
#include "IReader.h"
#include "util/Buffer.h"
#include "util/BufferReader.h"
#include "sequence/Sequence.h"
#include "sequence/SequenceEntry.h"
#include "fx/Echo.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>
using namespace aud;
static void check(bool b, const char *s) { if(!b) { std::cerr<<s<<'\n'; std::exit(1); } }
class Tone final : public ISound {
  std::shared_ptr<Buffer> data;
public:
  Tone() : data(std::make_shared<Buffer>(96000*sizeof(float))) {
    for(int i=0;i<96000;++i) data->getBuffer()[i]=float(0.2*std::sin(i*0.031));
  }
  std::shared_ptr<IReader> createReader() override {
    Specs specs; specs.rate=48000; specs.channels=CHANNELS_MONO;
    return std::make_shared<BufferReader>(data,specs);
  }
};
int main() {
  auto sound=std::make_shared<Tone>();
  Specs specs; specs.rate=48000; specs.channels=CHANNELS_MONO;
  Sequence scene(specs,24,false);
  auto a=scene.add(sound,0,1,0); a->setRelative(true);
  auto b=scene.add(sound,0,1,0); b->setRelative(true);
  auto mixed=scene.createReader();
  std::vector<float> out(10000);
  int n=10000; bool eos=false; mixed->read(n,eos,out.data());
  check(n==10000 && !eos,"sequence length");
  double maxerr=0,energy=0;
  for(int i=2500;i<n;++i) {
    maxerr=std::max(maxerr,std::fabs(double(out[i])-0.4*std::sin(i*0.031)));
    energy+=double(out[i])*out[i];
  }
  check(maxerr<2e-5 && energy>100,"production sum");
  auto other=scene.createReader();
  int m=9600; std::vector<float> forward(m); other->read(m,eos,forward.data());
  mixed->seek(4800); n=2400; mixed->read(n,eos,out.data());
  maxerr=0; for(int i=100;i<n;++i) maxerr=std::max(maxerr,std::fabs(double(out[i])-forward[4800+i]));
  check(maxerr<2e-5,"sequence seek");
  Echo echo(sound,0.001f,0.5f,1.0f,true);
  auto wet=echo.createReader(); n=256; wet->read(n,eos,out.data());
  check(n==256 && std::isfinite(out[255]),"echo read");
  check(std::fabs(out[100])>0.001,"echo nonzero");
  std::cout<<"SEQUENCE_BASELINE_OK frames=10000 energy="<<energy<<" seek_error="<<maxerr<<" echo_frames=256\n";
}
