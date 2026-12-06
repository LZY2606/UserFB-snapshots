float _sn_7_twice(float x){return x*2.0;}
vec3 _sn_7_twice(vec3 x){return x+vec3(1.0,2.0,3.0);}
void _sn_7_main(){float a=_sn_7_twice(2.0);vec3 b=_sn_7_twice(vec3(0.0,0.0,0.0));gl_FragColor=vec4(a,b);}
void main() {
  _sn_7_main();
}