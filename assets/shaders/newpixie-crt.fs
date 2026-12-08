#version 330 core

// newpixie CRT
// by Mattias Gustavsson
// adapted by Markofwitch

#define CURVATURE    1.0
#define WIGGLE       0.0
#define SCANROLL     1.0
#define VIGNETTE     1.0
#define GHOSTING     0.0
#define FRAME_COLOR  vec3(0.0, 0.0, 0.0)
#define OVERSCAN     0

uniform vec2      u_src_size;
uniform vec2      u_dst_size;
uniform uint      u_frame;

uniform sampler2D u_source;
uniform sampler2D u_buf1;           // accumulation / backbuffer
uniform sampler2D u_buf2;           // blur buffer

in  vec2 v_texcoord;
out vec4 out_color;

vec3 tsample(sampler2D samp, vec2 tc, float offs, vec2 res) {
    tc = tc * vec2(1.025, 0.92) + vec2(-0.0125, 0.04);
#if OVERSCAN == 0
    if (tc.x < 0.0 || tc.x > 1.0 || tc.y < 0.0 || tc.y > 1.0)
        return vec3(0.0);
#endif
    vec3 s = pow(abs(texture(samp, vec2(tc.x, 1.0 - tc.y)).rgb), vec3(2.2));
    return s * vec3(1.25);
}

vec3 filmic(vec3 c) {
    vec3 x = max(vec3(0.0), c - vec3(0.004));
    return (x * (6.2 * x + 0.5)) / (x * (6.2 * x + 1.7) + 0.06);
}

vec2 curve(vec2 uv) {
    uv = (uv - 0.5) * vec2(0.925, 1.095) * CURVATURE;
    uv.x *= 1.0 + pow(abs(uv.y) / 4.0, 2.0);
    uv.y *= 1.0 + pow(abs(uv.x) / 3.0, 2.0);
    uv /= CURVATURE;
    uv += 0.5;
    return uv * 0.92 + 0.04;
}

float rand(vec2 co) {
    return fract(sin(dot(co, vec2(12.9898, 78.233))) * 43758.5453);
}

void main() {
    vec2 frag_coord = v_texcoord * u_dst_size;

    float time = mod(float(u_frame), 849.0) * 36.0;

    vec2 curved_uv = mix(curve(v_texcoord), v_texcoord, 0.4);
    float scale    = -0.101;
    vec2 scuv      = curved_uv * (1.0 - scale) + scale * 0.5 + vec2(0.003, -0.001);

    float x = WIGGLE
        * sin(0.10 * time + curved_uv.y * 13.0)
        * sin(0.23 * time + curved_uv.y * 19.0)
        * sin(0.30 + 0.11 * time + curved_uv.y * 23.0) * 0.0012;
    x += sin(frag_coord.y * 1.5) / u_dst_size.x * 0.25;

    float time2 = mod(float(u_frame), 640.0);

    vec3 col;
    col.r = tsample(u_buf1, vec2(x + scuv.x + 0.0009, scuv.y + 0.0009), u_dst_size.y / 800.0, u_dst_size).x + 0.02;
    col.g = tsample(u_buf1, vec2(x + scuv.x + 0.0000, scuv.y - 0.0011), u_dst_size.y / 800.0, u_dst_size).y + 0.02;
    col.b = tsample(u_buf1, vec2(x + scuv.x - 0.0015, scuv.y + 0.0000), u_dst_size.y / 800.0, u_dst_size).z + 0.02;

    float luma = clamp(col.r * 0.299 + col.g * 0.587 + col.b * 0.114, 0.0, 1.0);
    luma = pow(1.0 - pow(luma, 2.0), 1.0);
    float i = (1.0 - luma) * 0.85 + 0.15;

    float ghs = 0.15 * GHOSTING;

    vec3 ghost_r = tsample(u_buf2,
        vec2(x - 0.014, -0.027) * 0.85
        + 0.007 * vec2(0.35 * sin(1.0/7.0 + 15.0*curved_uv.y + 0.90*time2),
                       0.35 * sin(2.0/7.0 + 10.0*curved_uv.y + 1.37*time2))
        + vec2(scuv.x + 0.001, scuv.y + 0.001),
        5.5 + 1.3 * sin(3.0/9.0 + 31.0*curved_uv.x + 1.70*time2),
        u_dst_size) * vec3(0.50, 0.25, 0.25);

    vec3 ghost_g = tsample(u_buf2,
        vec2(x - 0.019, -0.020) * 0.85
        + 0.007 * vec2(0.35 * cos(1.0/9.0 + 15.0*curved_uv.y + 0.50*time2),
                       0.35 * sin(2.0/9.0 + 10.0*curved_uv.y + 1.50*time2))
        + vec2(scuv.x + 0.000, scuv.y - 0.002),
        5.4 + 1.3 * sin(3.0/3.0 + 71.0*curved_uv.x + 1.90*time2),
        u_dst_size) * vec3(0.25, 0.50, 0.25);

    vec3 ghost_b = tsample(u_buf2,
        vec2(x - 0.017, -0.003) * 0.85
        + 0.007 * vec2(0.35 * sin(2.0/3.0 + 15.0*curved_uv.y + 0.70*time2),
                       0.35 * cos(2.0/3.0 + 10.0*curved_uv.y + 1.63*time2))
        + vec2(scuv.x - 0.002, scuv.y + 0.000),
        5.3 + 1.3 * sin(3.0/7.0 + 91.0*curved_uv.x + 1.65*time2),
        u_dst_size) * vec3(0.25, 0.25, 0.50);

    col += vec3(ghs * (1.0 - 0.299)) * pow(clamp(vec3(3.0) * ghost_r, vec3(0.0), vec3(1.0)), vec3(2.0)) * i;
    col += vec3(ghs * (1.0 - 0.587)) * pow(clamp(vec3(3.0) * ghost_g, vec3(0.0), vec3(1.0)), vec3(2.0)) * i;
    col += vec3(ghs * (1.0 - 0.114)) * pow(clamp(vec3(3.0) * ghost_b, vec3(0.0), vec3(1.0)), vec3(2.0)) * i;

    col *= vec3(0.95, 1.05, 0.95);
    col  = clamp(col*1.3 + 0.75*col*col + 1.25*col*col*col*col*col, vec3(0.0), vec3(10.0));

    float vig = (1.0 - 0.99*VIGNETTE) + 16.0*curved_uv.x*curved_uv.y*(1.0-curved_uv.x)*(1.0-curved_uv.y);
    col *= 1.3 * pow(vig, 0.5);

    float t = time * SCANROLL;
    float scans = clamp(0.35 + 0.18 * sin(6.0*t - curved_uv.y * u_dst_size.y * 1.5), 0.0, 1.0);
    col *= pow(scans, 0.9);

    col *= 1.0 - 0.23 * clamp(mod(frag_coord.x, 3.0) / 2.0, 0.0, 1.0);

    col = filmic(col);

    vec2 seed = curved_uv * u_dst_size;
    col -= 0.015 * pow(vec3(rand(seed + time),
                            rand(seed + time * 2.0),
                            rand(seed + time * 3.0)), vec3(1.5));

    col *= 1.0 - 0.004 * (sin(50.0*time + curved_uv.y*2.0) * 0.5 + 0.5);

    vec2 fuv = vec2(curved_uv.x, 1.0 - curved_uv.y);
    vec4 f   = vec4(FRAME_COLOR, 1.0);
    f.xyz    = mix(f.xyz, vec3(0.5), 0.5);
    float fvig = clamp(512.0 * fuv.x * fuv.y * (1.0-fuv.x) * (1.0-fuv.y), 0.2, 0.8);
    col = mix(col,
              mix(max(col, 0.0), pow(abs(f.xyz), vec3(1.4)) * fvig, f.w * f.w),
              vec3(0));

    out_color = vec4(col, 1.0);
}
