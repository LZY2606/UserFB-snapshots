#define _sn_4_inner _pg_4_
#define _pg_1_ _sn_1_scalar
#define _pg_2_ _sn_2_vector
#define _pg_3_ _sn_3_inner
#define _pg_4_ _pg_3_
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
void _sn_3_inner(float x, vec3 v, out float rf, out vec3 rv){rf=_sn_3_shade(x);rv=_sn_3_shade(v);}
void _sn_4_main(){float rf;vec3 rv;_sn_4_inner(5.0,vec3(1.0,1.0,1.0),rf,rv);gl_FragColor=vec4(rf,rv);}
void main() {
  _sn_4_main();
}