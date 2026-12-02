#include "exhaleDecl.h"
#include <vector>
#include <limits>
int main(){
 if(exhaleSetShortGroupingRdo(nullptr,0)!=1)return 1;
 std::vector<int32_t> pcm(2048);std::vector<unsigned char> out(65536),cfg(128);
 auto *e=exhaleCreate(pcm.data(),out.data(),48000,2,1024,4,3,true,false);if(!e)return 2;
 if(exhaleSetShortGroupingRdo(e,1e-4)!=0||exhaleSetShortGroupingRdo(e,std::numeric_limits<double>::quiet_NaN())!=1)return 3;
 uint32_t n=0;if(exhaleInitEncoder(e,cfg.data(),&n)||n==0)return 4;
 if(exhaleSetShortGroupingRdo(e,0)!=1)return 5;
 return exhaleDelete(e);
}
