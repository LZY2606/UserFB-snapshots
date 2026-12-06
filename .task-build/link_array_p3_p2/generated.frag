#define _pg_8_ _sn_11_pick2
#define _pg_7_ _sn_10_pick3
float _pg_8_(float a[2]);
float _sn_12_pick(float a[2]) {
  float _pg_8_return;

  _pg_8_return = _pg_8_(a);
  return _pg_8_return;
};
float _pg_7_(float a[3]);
float _sn_12_pick(float a[3]) {
  float _pg_7_return;

  _pg_7_return = _pg_7_(a);
  return _pg_7_return;
}
float _sn_11_pick2(float a[2]){return a[0]+a[1];}
float _sn_10_pick3(float a[3]){return a[0]+a[1]+a[2];}
void _sn_12_main(){float x[2];x[0]=1.0;x[1]=2.0;float y[3];y[0]=3.0;y[1]=4.0;y[2]=5.0;float r=_sn_12_pick(x)+_sn_12_pick(y);gl_FragColor=vec4(r);}
void main() {
  _sn_12_main();
}