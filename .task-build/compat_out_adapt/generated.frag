#define _pg_24_ _sn_29_provider
float _pg_24_(vec3 color);
void _sn_30_callback(in vec3 color, out float value) {
  value = _pg_24_(color);
}
float _sn_29_provider(vec3 color){return color.x*2.0;}
void _sn_30_main(){float v;_sn_30_callback(vec3(3.0,0.0,0.0),v);gl_FragColor=vec4(v);}
void main() {
  _sn_30_main();
}