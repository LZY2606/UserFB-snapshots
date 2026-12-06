#define _pg_3_ _sn_4_tweakf
#define _pg_4_ _sn_5_tweakv
void _pg_3_(inout float v, out float w);
void _sn_6_tweak(inout float v, out float w) {
  float v_i_o;

  _pg_3_(v, w);
};
void _pg_4_(inout vec3 v, out vec3 w);
void _sn_6_tweak(inout vec3 v, out vec3 w) {
  vec3 v_i_o;

  _pg_4_(v, w);
}
void _sn_4_tweakf(inout float v, out float w){v=v*3.0;w=v+1.0;}
void _sn_5_tweakv(inout vec3 v, out vec3 w){v=v+vec3(1.0,2.0,3.0);w=v*2.0;}
void _sn_6_main(){float a=2.0;float b;_sn_6_tweak(a,b);vec3 c=vec3(1.0,1.0,1.0);vec3 d;_sn_6_tweak(c,d);gl_FragColor=vec4(b,d);}
void main() {
  _sn_6_main();
}