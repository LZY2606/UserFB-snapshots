#version 400
uniform float q2 = 1.5;
out vec4 root;

float mx_sensitivity(float q0, out float g0, out float g1, out float g2)
{
    g0 = 0.0;
    g1 = 0.0;
    g2 = 0.0;
    vec3 a2 = vec3(0.06, 0.12, 0.18);
    vec3 p0 = vec3(0.7, 1.3, 2.1);
    vec3 a0 = vec3(-0.03767, 0.20276, -0.11297);
    vec3 prod = a2 * q2;
    a0 = a0 + prod;
    g0 = a0[0];
    g1 = a0[1];
    g2 = g2 + (((a2 * p0)[0] + (a2 * p0)[1] + (a2 * p0)[2]));
    return 1.0;
}

void main()
{
    float m0 = 0.0;
    float m1 = 0.0;
    float m2 = 0.0;
    float v = mx_sensitivity(0.0, m0, m1, m2);
    root = vec4(v, m0, m1, m2);
}
