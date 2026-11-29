#include "opennurbs.h"
#include "opennurbs_shell_orient.h"
#include "opennurbs_shell_integrals.h"
#include "finite.h"
#include <iostream>
#include <memory>
#include <vector>
int main(){try{
 ON::Begin();const ON_3dPoint p[8]={ON_3dPoint(0,0,0),ON_3dPoint(1,0,0),ON_3dPoint(1,1,0),ON_3dPoint(0,1,0),ON_3dPoint(0,0,1),ON_3dPoint(1,0,1),ON_3dPoint(1,1,1),ON_3dPoint(0,1,1)};
 std::unique_ptr<ON_Brep> b(ON_BrepBox(p));b->FlipFace(b->m_F[2]);
 ON_ShellOrientationReport r;
 if(!ON_OrientBrepShells(*b,1e-8,14,r,nullptr))throw std::runtime_error("ORIENT_REJECTED");
 if(r.face_shell!=std::vector<int>(6,0)||r.parent!=std::vector<int>{-1}||r.depth!=std::vector<int>{0}||r.signed_volume.size()!=1)throw std::runtime_error("REPORT_SHAPE");
 task_close(r.signed_volume[0],1.0,1e-8,"signed_volume");
 if(!b->IsSolid()||b->SolidOrientation()!=1)throw std::runtime_error("SOLID_CACHE");
 ON_3dPoint pos;ON_3dVector area;
 auto& f=b->m_F[0];double u=f.Domain(0).Mid(),v=f.Domain(1).Mid();
 if(!ON_EvaluateShellFace(f,u,v,pos,area))throw std::runtime_error("FACE_EVAL");
 ON_3dPoint expected;ON_3dVector du,dv;if(!f.Ev1Der(u,v,expected,du,dv))return 3;
 auto normal=ON_CrossProduct(du,dv);if(f.m_bRev)normal=-normal;
 for(int k=0;k<3;k++){task_close(pos[k],expected[k],1e-12,"position");task_close(area[k],normal[k],1e-12,"area_normal");}
 if(!(area.Length()>0))return 4;
 auto old=r;
 if(ON_OrientBrepShells(*b,-1,14,r,nullptr))throw std::runtime_error("INVALID_ACCEPTED");
 if(r.signed_volume!=old.signed_volume||r.depth!=old.depth||!b->IsSolid())return 5;
 if(!ON_OrientBrepShells(*b,1e-8,14,r,nullptr))return 6;
 task_close(r.signed_volume[0],1,1e-8,"stable_volume");
 std::cout<<"API_COMPLETE orientation_and_integrals\n";return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
