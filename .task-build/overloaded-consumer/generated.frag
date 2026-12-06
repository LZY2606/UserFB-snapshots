#define _pg_1_ _sn_1_scalar
#define _pg_2_ _sn_2_vector
float _pg_1_(float x);
float _sn_3_shade(float x) {
  float _pg_1_return;

  _pg_1_return = _pg_1_(x);
  return _pg_1_return;
};
vec3 _pg_2_(vec3 x);
vec3 _sn_3_shade(vec3 x) {
  vec3 _pg_2_return;

  _pg_2_return = _pg_2_(x);
  return _pg_2_return;
}
float _sn_1_scalar(float x){return x*2.0;}
vec3 _sn_2_vector(vec3 x){return x+vec3(1.0,2.0,3.0);}
void _sn_3_main(){float a=_sn_3_shade(2.0);vec3 b=_sn_3_shade(vec3(1.0,2.0,3.0));gl_FragColor=vec4(a,b);}
void main() {
  _sn_3_main();
}