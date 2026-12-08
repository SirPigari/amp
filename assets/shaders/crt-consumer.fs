#version 300 es
precision highp float;

/*

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License
   as published by the Free Software Foundation; either version 2
   of the License, or (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

/*
   CRT Consumer Shader adapted by Markofwitch
*/

uniform vec2      u_src_size;
uniform vec2      u_dst_size;
uniform uint      u_frame;

uniform sampler2D u_source;
uniform sampler2D u_buf1; // unused
uniform sampler2D u_buf2; // unused

#define BLURX           0.25        // Convergence X           [-4 .. 4]
#define BLURY          -0.10        // Convergence Y           [-4 .. 4]

#define WARPX           0.03        // Curvature X             [0 .. 0.12]
#define WARPY           0.04        // Curvature Y             [0 .. 0.12]

#define CORNER          0.03        // Corner size             [0 .. 0.10]
#define SMOOTHNESS    400.0         // Border smoothness       [100 .. 600]

#define INTER           0.0         // Interlacing toggle      [0 or 1]
#define DOWNSCALE       2.0         // Interlacing downscale   [1 .. 8]

#define SCANLOW         6.0         // Beam low                [1 .. 15]
#define SCANHIGH        8.0         // Beam high               [1 .. 15]
#define BEAMLOW         1.45        // Scanlines dark          [0.5 .. 2.5]
#define BEAMHIGH        1.05        // Scanlines bright        [0.5 .. 2.5]

#define PRE_SCALE       1.5         // Pre-scale sharpening    [1 .. 4]

#define BRIGHTBOOST1    1.25        // Bright boost dark px    [0 .. 3]
#define BRIGHTBOOST2    1.0         // Bright boost bright px  [0 .. 3]
#define PRESERVE        0.98        // Protect white on masks  [0 .. 1]
#define POSTBR          1.0         // Post brightness         [0 .. 2.5]
#define CONTRAST        1.0         // Contrast (1.0 = off)    [0 .. 2]

#define GLOW            3.0         // Glow pixels per axis    [1 .. 6]
#define QUALITY         1.0         // Glow quality            [0.25 .. 4]
#define GLOW_STR        0.3         // Glow intensity          [0 .. 2]

#define NOIS            0.0         // Add noise               [0 .. 32]

#define SHADOWMASK      0.0         // mask type               [-1 .. 8]
#define MASKSIZE        1.0         // mask size               [1 .. 2]
#define MASKDARK        0.2         // mask dark               [0 .. 2]
#define MASKLIGHT       1.5         // mask light              [0 .. 2]

#define SLOTMASK        0.0         // Slot mask strength      [0 .. 1]
#define SLOTWIDTH       2.0         // Slot mask width         [1 .. 6]
#define DOUBLE_SLOT     1.0         // Slot mask height        [1 or 2]
#define SLOTMS          1.0         // Slot mask size          [1 .. 2]

#define GAMMA_OUT       2.25        // Gamma out               [0 .. 4]
#define SAT             1.0         // Saturation              [0 .. 2]

// Color temperature  (0 = off, neg = cooler, pos = warmer)
#define WP              0.0         // Color temperature %     [-100 .. 100]

#define RG              0.0         // Red   -> Green tint       [-1 .. 1]
#define RB              0.0         // Red   -> Blue  tint       [-1 .. 1]
#define GR              0.0         // Green -> Red   tint       [-1 .. 1]
#define GB              0.0         // Green -> Blue  tint       [-1 .. 1]
#define BR              0.0         // Blue  -> Red   tint       [-1 .. 1]
#define BG              0.0         // Blue  -> Green tint       [-1 .. 1]

#define VIGNETTE        0.0         // Vignette on/off         [0 or 1]
#define VPOWER          0.15        // Vignette power          [0 .. 1]
#define VSTR           40.0         // Vignette strength       [0 .. 50]

// Palette fixes  (0 = off, 1 = Sega x1.0667, 2 = Atari ST x2.0)
#define PALETTE_FIX     0.0         // Palette fix             [0 .. 2]

#define SRC_TEXEL  (1.0 / u_src_size)

#define iTime  (float(u_frame) / 2.0)
#define iTimer (float(u_frame) / 60.0)

in  vec2 vTexCoord;
out vec4 FragColor;

const mat3 D65_to_XYZ = mat3(
     0.4306190,  0.2220379,  0.0201853,
     0.3415419,  0.7066384,  0.1295504,
     0.1783091,  0.0713236,  0.9390944);

const mat3 XYZ_to_D65 = mat3(
     3.0628971, -0.9692660,  0.0678775,
    -1.3931791,  1.8760108, -0.2288548,
    -0.4757517,  0.0415560,  1.0693490);

const mat3 D50_to_XYZ = mat3(
     0.4552773,  0.2323025,  0.0145457,
     0.3675500,  0.7077956,  0.1049154,
     0.1413926,  0.0599019,  0.7057489);

const mat3 XYZ_to_D50 = mat3(
     2.9603944, -0.9787684,  0.0844874,
    -1.4678519,  1.9161415, -0.2545973,
    -0.4685105,  0.0334540,  1.4216174);

vec2 warp(vec2 pos) {
    pos = pos * 2.0 - 1.0;
    pos *= vec2(1.0 + (pos.y * pos.y) * WARPX,
                1.0 + (pos.x * pos.x) * WARPY);
    return pos * 0.5 + 0.5;
}

float sw(float y, float l) {
    float beam = mix(SCANLOW,  SCANHIGH,  y);
    float scan = mix(BEAMLOW,  BEAMHIGH,  l);
    float ex   = y * scan;
    return exp2(-beam * ex * ex);
}

vec3 mask(vec2 x, vec3 col, float l) {
    x = floor(x / MASKSIZE);

    if (SHADOWMASK == 0.0)
    {
        float m = fract(x.x * 0.4999);
        if (m < 0.4999) return vec3(1.0,      MASKDARK, 1.0);
        else            return vec3(MASKDARK,  1.0,      MASKDARK);
    }

    else if (SHADOWMASK == 1.0)
    {
        vec3  mask = vec3(MASKDARK, MASKDARK, MASKDARK);
        float line = MASKLIGHT;
        float odd  = 0.0;

        if (fract(x.x / 6.0) < 0.5)             odd  = 1.0;
        if (fract((x.y + odd) / 2.0) < 0.5)     line = MASKDARK;

        float m = fract(x.x / 3.0);
        if      (m < 0.333) mask.b = MASKLIGHT;
        else if (m < 0.666) mask.g = MASKLIGHT;
        else                mask.r = MASKLIGHT;

        mask *= line;
        return mask;
    }

    else if (SHADOWMASK == 2.0)
    {
        float m = fract(x.x * 0.3333);
        if (m < 0.3333) return vec3(MASKDARK,  MASKDARK,  MASKLIGHT);
        if (m < 0.6666) return vec3(MASKDARK,  MASKLIGHT, MASKDARK);
        else            return vec3(MASKLIGHT,  MASKDARK,  MASKDARK);
    }

    if (SHADOWMASK == 3.0)
    {
        float m = fract(x.x * 0.5);
        if (m < 0.5) return vec3(1.0,     1.0,     1.0);
        else         return vec3(MASKDARK, MASKDARK, MASKDARK);
    }

    else if (SHADOWMASK == 4.0)
    {
        vec3  mask = vec3(col.rgb);
        float line = MASKLIGHT;
        float odd  = 0.0;

        if (fract(x.x / 4.0) < 0.5)             odd  = 1.0;
        if (fract((x.y + odd) / 2.0) < 0.5)     line = MASKDARK;

        float m = fract(x.x / 2.0);
        if (m < 0.5) { mask.r = 1.0; mask.b = 1.0; }
        else           mask.g = 1.0;

        mask *= line;
        return mask;
    }

    else if (SHADOWMASK == 5.0)
    {
        vec3 mask = vec3(1.0, 1.0, 1.0);

        if (fract(x.x / 4.0) < 0.5)
        {
            if (fract(x.y / 3.0) < 0.666)
            {
                if (fract(x.x / 2.0) < 0.5) mask = vec3(1.0,      MASKDARK, 1.0);
                else                         mask = vec3(MASKDARK,  1.0,      MASKDARK);
            }
            else mask *= l;
        }
        else if (fract(x.x / 4.0) >= 0.5)
        {
            if (fract(x.y / 3.0) > 0.333)
            {
                if (fract(x.x / 2.0) < 0.5) mask = vec3(1.0,      MASKDARK, 1.0);
                else                         mask = vec3(MASKDARK,  1.0,      MASKDARK);
            }
            else mask *= l;
        }
        return mask;
    }

    else if (SHADOWMASK == 6.0)
    {
        vec3 mask = vec3(MASKDARK, MASKDARK, MASKDARK);

        if (fract(x.x / 6.0) < 0.5)
        {
            if (fract(x.y / 4.0) < 0.75)
            {
                if      (fract(x.x / 3.0) < 0.3333) mask.r = MASKLIGHT;
                else if (fract(x.x / 3.0) < 0.6666) mask.g = MASKLIGHT;
                else                                 mask.b = MASKLIGHT;
            }
        }
        else if (fract(x.x / 6.0) >= 0.5)
        {
            if (fract(x.y / 4.0) >= 0.5 || fract(x.y / 4.0) < 0.25)
            {
                if      (fract(x.x / 3.0) < 0.3333) mask.r = MASKLIGHT;
                else if (fract(x.x / 3.0) < 0.6666) mask.g = MASKLIGHT;
                else                                 mask.b = MASKLIGHT;
            }
        }
        return mask;
    }

    else if (SHADOWMASK == 7.0)
    {
        float m = fract(x.x * 0.3333);
        if (m < 0.3333) return vec3(MASKDARK,            MASKLIGHT,            MASKLIGHT * col.b);
        if (m < 0.6666) return vec3(MASKLIGHT * col.r,   MASKDARK,             MASKLIGHT);
        else            return vec3(MASKLIGHT,            MASKLIGHT * col.g,    MASKDARK);
    }

    else if (SHADOWMASK == 8.0)
    {
        vec3  mask  = vec3(MASKDARK, MASKDARK, MASKDARK);
        float left  = 0.0;
        if (fract(x.x / 6.0) < 0.5) left = 1.0;

        float m = fract(x.x / 3.0);
        if      (m < 0.333) mask.b = 0.9;
        else if (m < 0.666) mask.g = 0.9;
        else                mask.r = 0.9;

        if (mod(x.y, 2.0) == 1.0 && left == 1.0 ||
            mod(x.y, 2.0) == 0.0 && left == 0.0)
            mask *= MASKLIGHT;

        return mask;
    }

    return vec3(1.0);
}

float slot_mask(vec2 pos, vec3 c) {
    if (SLOTMASK == 0.0) return 1.0;

    pos      = floor(pos / SLOTMS);
    float mx = pow(max(max(c.r, c.g), c.b), 1.33);
    float mlen    = SLOTWIDTH * 2.0;
    float px      = fract(pos.x / mlen);
    float py      = floor(fract(pos.y / (2.0 * DOUBLE_SLOT)) * 2.0 * DOUBLE_SLOT);
    float slot_dark = mix(1.0 - SLOTMASK, 1.0 - 0.80 * SLOTMASK, mx);
    float slot      = 1.0 + 0.7 * SLOTMASK * (1.0 - mx);

    if      (py == 0.0         && px <  0.5) slot = slot_dark;
    else if (py == DOUBLE_SLOT && px >= 0.5) slot = slot_dark;

    return slot;
}

mat4 contrast_matrix(float c) {
    float t = (1.0 - c) / 2.0;
    return mat4(c, 0, 0, 0,
                0, c, 0, 0,
                0, 0, c, 0,
                t, t, t, 1);
}

mat3 vign(float l) {
    vec2  vpos = vTexCoord;
    vpos  *= 1.0 - vpos.xy;
    float vig = vpos.x * vpos.y * VSTR;
    vig = min(pow(vig, VPOWER), 1.0);
    if (VIGNETTE == 0.0) vig = 1.0;
    return mat3(vig, 0,   0,
                0,   vig, 0,
                0,   0,   vig);
}

vec3 saturation(vec3 textureColor) {
    float luminance = length(textureColor.rgb) * 0.5775;

    vec3 lw = vec3(0.4, 0.5, 0.1);
    if (luminance < 0.5) lw = lw * lw + lw * lw;

    luminance = dot(textureColor.rgb, lw);
    vec3 grey = vec3(luminance);
    return mix(grey, textureColor.rgb, SAT);
}

vec3 glow0(vec2 texcoord, vec3 col) {
    vec2 size = SRC_TEXEL / QUALITY;
    vec3 sum  = vec3(0.0);

    for (float x = -GLOW; x <= GLOW; x += 1.0)
    {
        float factor = 1.0 / GLOW;
        for (float y = -GLOW; y <= GLOW; y += 1.0)
        {
            vec2 offset = vec2(x, y) * size;
            vec3 c01    = texture(u_source, texcoord + offset).rgb * factor;
            c01 = c01 * c01;
            sum += c01;
        }
    }
    return (GLOW_STR * sum / (GLOW * GLOW));
}

float noise(vec2 co) {
    return fract(sin(iTimer * dot(co, vec2(12.9898, 78.233))) * 43758.5453);
}

float corner0(vec2 coord) {
    coord = (coord - 0.5) * 1.0 + 0.5;
    coord = min(coord, 1.0 - coord) * vec2(1.0, u_src_size.y / u_src_size.x);

    vec2 cdist = vec2(CORNER);
    coord = (cdist - min(coord, cdist));
    float dist = sqrt(dot(coord, coord));
    return clamp((cdist.x - dist) * SMOOTHNESS, 0.0, 1.0);
}

void main() {
    vec2 pos      = warp(vTexCoord.xy);
    vec2 tex_size = u_src_size;

    vec2 pC4 = pos + 0.5 / tex_size;
    vec2 fp  = fract(pos * tex_size);

    if (INTER < 0.5 && tex_size.y > 400.0)
        fp.y = fract(pos.y * tex_size.y / DOWNSCALE);

    vec4 res = vec4(1.0);

    res = texture(u_source, pC4);
    {
        vec2 texel         = pos * tex_size;
        vec2 texel_floored = floor(texel);

        float scale        = PRE_SCALE;
        float region_range = 0.5 - 0.5 / scale;

        vec2 center_dist = fp - 0.5;
        vec2 fpp         = (center_dist - clamp(center_dist, -region_range, region_range)) * scale + 0.5;
        vec2 mod_texel   = texel_floored + fpp;
        vec2 coords      = mod_texel / u_src_size;

        vec3 sample1 = texture(u_source, vec2(coords.x + BLURX * SRC_TEXEL.x,
                                              coords.y - BLURY * SRC_TEXEL.y)).rgb;
        vec3 sample2 = texture(u_source, coords).rgb;
        vec3 sample3 = texture(u_source, vec2(coords.x - BLURX * SRC_TEXEL.x,
                                              coords.y + BLURY * SRC_TEXEL.y)).rgb;

        vec3 color = vec3(sample1.r * 0.50 + sample2.r * 0.50,
                          sample1.g * 0.25 + sample2.g * 0.50 + sample3.g * 0.25,
                          sample2.b * 0.50 + sample3.b * 0.50);

        if (PALETTE_FIX != 0.0)
        {
            if      (PALETTE_FIX == 1.0) color *= 1.0667;
            else if (PALETTE_FIX == 2.0) color *= 2.0;
        }

        if (WP != 0.0)
        {
            vec3 warmer = XYZ_to_D65 * (D50_to_XYZ * color);
            vec3 cooler = XYZ_to_D50 * (D65_to_XYZ * color);
            float m     = abs(WP) / 100.0;
            vec3  comp  = (WP < 0.0) ? cooler : warmer;
            comp  = clamp(comp, 0.0, 1.0);
            color = mix(color, comp, m);
        }

        mat3 hue = mat3(1.0, RG,  RB,
                        GR,  1.0, GB,
                        BR,  BG,  1.0);
        color = hue * color;

        color = (2.0 * pow(color, vec3(2.8))) - pow(color, vec3(3.6));

        float lum = color.r * 0.3 + color.g * 0.6 + color.b * 0.1;
        float f   = fract(fp.y - 0.5);

        if (!(INTER > 0.5 && tex_size.y > 400.0))
            color = color * sw(f, lum) + color * sw(1.0 - f, lum);

        float lum1 = color.r * 0.3 + color.g * 0.6 + color.b * 0.1;

        color *= mix(mask(vTexCoord * u_dst_size, color, lum1),
                     vec3(1.0),
                     lum1 * PRESERVE);

        if (SLOTMASK != 0.0)
            color *= slot_mask(vTexCoord * u_dst_size * 1.0001, color);

        color *= mix(BRIGHTBOOST1, BRIGHTBOOST2, max(max(color.r, color.g), color.b));

        color = pow(color, vec3(1.0 / GAMMA_OUT));

        if (GLOW_STR != 0.0)
            color += glow0(coords, color);

        if (SAT != 1.0)      color = saturation(color);

        if (CORNER != 0.0)   color *= corner0(pC4);

        if (NOIS != 0.0)     color *= 1.0 + noise(coords * 2.0) / NOIS;

        color *= mix(1.0, POSTBR, lum);

        res = vec4(color, 1.0);

        if (CONTRAST != 1.0)
            res = contrast_matrix(CONTRAST) * res;

        if (INTER > 0.5 && u_src_size.y > 400.0 && fract(iTime) < 0.5)
            res *= 0.95;

        res.rgb *= vign(lum);
    }

    FragColor = res;
}
