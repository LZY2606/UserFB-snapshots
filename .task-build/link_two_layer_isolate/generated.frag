#define _sn_16_inner _pg_12_
#define _pg_9_ _sn_13_scalar
#define _pg_10_ _sn_14_vector
#define _pg_11_ _sn_15_inner
#define _pg_12_ _pg_11_
float _pg_9_(float x);
float _sn_15_shade(float x) {
  float _pg_9_return;

  _pg_9_return = _pg_9_(x);
  return _pg_9_return;
};
vec3 _pg_10_(vec3 x);
vec3 _sn_15_shade(vec3 x) {
  vec3 _pg_10_return;

  _pg_10_return = _pg_10_(x);
  return _pg_10_return;
}
float _sn_13_scalar(float x){return x*2.0;}
vec3 _sn_14_vector(vec3 x){return x+vec3(1.0,2.0,3.0);}
void _sn_15_inner(float x, vec3 v, out float rf, out vec3 rv){rf=_sn_15_shade(x);rv=_sn_15_shade(v);}
void _sn_16_main(){float rf;vec3 rv;_sn_16_inner(5.0,vec3(1.0,1.0,1.0),rf,rv);gl_FragColor=vec4(rf,rv);}
void main() {
  _sn_16_main();
}