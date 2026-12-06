#define _pg_1_ _sn_1_pick2
#define _pg_2_ _sn_2_pick3
float _pg_1_(float a[2]);
float _sn_3_pick(float a[2]) {
  float _pg_1_return;

  _pg_1_return = _pg_1_(a);
  return _pg_1_return;
};
float _pg_2_(float a[3]);
float _sn_3_pick(float a[3]) {
  float _pg_2_return;

  _pg_2_return = _pg_2_(a);
  return _pg_2_return;
}
float _sn_1_pick2(float a[2]){return a[0]+a[1];}
float _sn_2_pick3(float a[3]){return a[0]+a[1]+a[2];}
void _sn_3_main(){float x[2];x[0]=1.0;x[1]=2.0;float y[3];y[0]=3.0;y[1]=4.0;y[2]=5.0;float r=_sn_3_pick(x)+_sn_3_pick(y);gl_FragColor=vec4(r);}
void main() {
  _sn_3_main();
}