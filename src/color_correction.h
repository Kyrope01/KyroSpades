#ifndef COLOR_CORRECTION_H
#define COLOR_CORRECTION_H

/* KyroSpades' neutral SDR grade replaces the original ZeroSpades-style
 * S-curve, which darkened already shaded voxel faces. Lift toward white
 * without a channel bias, then boost muted colors within channel headroom. */

/* Shared verbatim by the Core/GLES and legacy GLSL programs. */
#define COLOR_CORRECTION_GLSL \
        "uniform float pp_cc_enabled;\n" \
        "uniform float pp_enhanced_visuals;\n" \
        "vec3 colorCorrect(vec3 c) {\n" \
        "    if(pp_cc_enabled >= 0.5) {\n" \
        "        c = clamp(c, 0.0, 1.0);\n" \
        "        float peak = max(c.r, max(c.g, c.b));\n" \
        "        c *= 1.0 + 0.24 * (1.0 - peak);\n" \
        "        float lo = min(c.r, min(c.g, c.b));\n" \
        "        float hi = max(c.r, max(c.g, c.b));\n" \
        "        float y = dot(c, vec3(0.299, 0.587, 0.114));\n" \
        "        float boost = 0.12 * (1.0 - (hi - lo));\n" \
        "        boost = min(boost, min(lo / max(y - lo, 0.001), (1.0 - hi) / max(hi - y, 0.001)));\n" \
        "        c = clamp(c + (c - vec3(y)) * boost, 0.0, 1.0);\n" \
        "    }\n" \
        "    if(pp_enhanced_visuals >= 0.5) {\n" \
        "        float grey = dot(c, vec3(0.299, 0.587, 0.114));\n" \
        "        c = clamp(vec3(grey) + (c - vec3(grey)) * 1.16, 0.0, 1.0);\n" \
        "        c = clamp(c * 0.88 + (c * c * (3.0 - 2.0 * c)) * 0.12, 0.0, 1.0);\n" \
        "    }\n" \
        "    return c;\n" \
        "}\n"


#endif
