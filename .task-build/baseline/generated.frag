#define _sn_2_shade _pg_1_
#define _pg_1_ _sn_1_twice
float _sn_1_twice(float x){return x*2.0;}
void _sn_2_main(){gl_FragColor=vec4(_sn_2_shade(2.0));}
void main() {
  _sn_2_main();
}