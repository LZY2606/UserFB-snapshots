#define _pg_26_ _sn_33_scalar
#define _pg_27_ _sn_34_vector
float _pg_26_(float x);
float _sn_35_shade(float x) {
  float _pg_26_return;

  _pg_26_return = _pg_26_(x);
  return _pg_26_return;
};
vec3 _pg_27_(vec3 x);
vec3 _sn_35_shade(vec3 x) {
  vec3 _pg_27_return;

  _pg_27_return = _pg_27_(x);
  return _pg_27_return;
}
float _sn_33_scalar(float x){return x*2.0;}
vec3 _sn_34_vector(vec3 x){return x+vec3(1.0,2.0,3.0);}
void _sn_35_main(){gl_FragColor=vec4(_sn_35_shade(2.0),_sn_35_shade(vec3(1.0,2.0,3.0)));}
void main() {
  _sn_35_main();
}