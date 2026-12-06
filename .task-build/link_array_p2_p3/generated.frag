#define _pg_5_ _sn_7_pick2
#define _pg_6_ _sn_8_pick3
float _pg_5_(float a[2]);
float _sn_9_pick(float a[2]) {
  float _pg_5_return;

  _pg_5_return = _pg_5_(a);
  return _pg_5_return;
};
float _pg_6_(float a[3]);
float _sn_9_pick(float a[3]) {
  float _pg_6_return;

  _pg_6_return = _pg_6_(a);
  return _pg_6_return;
}
float _sn_7_pick2(float a[2]){return a[0]+a[1];}
float _sn_8_pick3(float a[3]){return a[0]+a[1]+a[2];}
void _sn_9_main(){float x[2];x[0]=1.0;x[1]=2.0;float y[3];y[0]=3.0;y[1]=4.0;y[2]=5.0;float r=_sn_9_pick(x)+_sn_9_pick(y);gl_FragColor=vec4(r);}
void main() {
  _sn_9_main();
}