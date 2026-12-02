#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>
#include <cassert>
#include <cmath>
#include <algorithm>
int main(){
 glm::vec3 ref(-2,3,4),tr(0),sk(0);glm::quat qr(1,0,0,0);glm::mat4 m=glm::recompose(ref,qr,tr,sk,glm::vec4(0,0,0,1));
 glm::vec3 scale(9),translation(9),shear(9);glm::quat q(9,9,9,9);
 assert(glm::decomposeContinuous(m,ref,qr,scale,q,translation,shear));
 assert(scale.x<0&&scale.y>0&&scale.z>0&&glm::dot(q,qr)>0.999f);
 const auto check=glm::recompose(scale,q,translation,shear,glm::vec4(0,0,0,1));
 for(int c=0;c<4;c++)for(int r=0;r<4;r++)assert(std::abs(check[c][r]-m[c][r])<2e-5f);
 auto old=scale;auto oldq=q;assert(!glm::decomposeContinuous(m,ref,glm::quat(0,0,0,0),scale,q,translation,shear));
 assert(scale==old&&q==oldq);

 glm::vec3 sourceShear(0.2f,-0.1f,0.3f);glm::quat sourceRotation=glm::angleAxis(0.3f,glm::vec3(0,0,1));
 auto sheared=glm::recompose(ref,sourceRotation,glm::vec3(2,-1,3),sourceShear,glm::vec4(0,0,0,1));
 assert(glm::decomposeContinuous(sheared,glm::vec3(0),sourceRotation,scale,q,translation,shear));
 assert(std::abs(glm::dot(glm::normalize(q),sourceRotation))>0.999f);
 auto rebuilt=glm::recompose(scale,q,translation,shear,glm::vec4(0,0,0,1));
 for(int c=0;c<4;c++)for(int r=0;r<4;r++)assert(std::abs(rebuilt[c][r]-sheared[c][r])<2e-5f*std::max(1.f,std::abs(sheared[c][r])));
}
