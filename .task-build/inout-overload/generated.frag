#define _pg_1_ _sn_1_tweakf
#define _pg_2_ _sn_2_tweakv
void _pg_1_(inout float v, out float w);
void _sn_3_tweak(inout float v, out float w) {
  float v_i_o;

  _pg_1_(v, w);
};
void _pg_2_(inout vec3 v, out vec3 w);
void _sn_3_tweak(inout vec3 v, out vec3 w) {
  vec3 v_i_o;

  _pg_2_(v, w);
}
void _sn_1_tweakf(inout float v, out float w){v=v*3.0;w=v+1.0;}
void _sn_2_tweakv(inout vec3 v, out vec3 w){v=v+vec3(1.0,2.0,3.0);w=v*2.0;}
void _sn_3_main(){float a=2.0;float b;_sn_3_tweak(a,b);vec3 c=vec3(1.0,1.0,1.0);vec3 d;_sn_3_tweak(c,d);gl_FragColor=vec4(b,d);}
void main() {
  _sn_3_main();
}