#define _sn_20_inner _pg_16_
#define _pg_13_ _sn_17_scalar
#define _pg_14_ _sn_18_vector
#define _pg_15_ _sn_19_inner
#define _pg_16_ _pg_15_
float _pg_13_(float x);
float _sn_19_shade(float x) {
  float _pg_13_return;

  _pg_13_return = _pg_13_(x);
  return _pg_13_return;
};
vec3 _pg_14_(vec3 x);
vec3 _sn_19_shade(vec3 x) {
  vec3 _pg_14_return;

  _pg_14_return = _pg_14_(x);
  return _pg_14_return;
}
float _sn_17_scalar(float x){return x*2.0;}
vec3 _sn_18_vector(vec3 x){return x+vec3(1.0,2.0,3.0);}
void _sn_19_inner(float x, vec3 v, out float rf, out vec3 rv){rf=_sn_19_shade(x);rv=_sn_19_shade(v);}
void _sn_20_main(){float rf;vec3 rv;_sn_20_inner(5.0,vec3(1.0,1.0,1.0),rf,rv);gl_FragColor=vec4(rf,rv);}
void main() {
  _sn_20_main();
}