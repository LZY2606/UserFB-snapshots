#define _pg_4_ _sn_5_pick2
#define _pg_3_ _sn_4_pick3
float _pg_4_(float a[2]);
float _sn_6_pick(float a[2]) {
  float _pg_4_return;

  _pg_4_return = _pg_4_(a);
  return _pg_4_return;
};
float _pg_3_(float a[3]);
float _sn_6_pick(float a[3]) {
  float _pg_3_return;

  _pg_3_return = _pg_3_(a);
  return _pg_3_return;
}
float _sn_5_pick2(float a[2]){return a[0]+a[1];}
float _sn_4_pick3(float a[3]){return a[0]+a[1]+a[2];}
void _sn_6_main(){float x[2];x[0]=1.0;x[1]=2.0;float y[3];y[0]=3.0;y[1]=4.0;y[2]=5.0;float r=_sn_6_pick(x)+_sn_6_pick(y);gl_FragColor=vec4(r);}
void main() {
  _sn_6_main();
}