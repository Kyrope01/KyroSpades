#ifndef COLOR_CORRECTION_H
#define COLOR_CORRECTION_H

/* KyroSpades' neutral SDR grade replaces the original ZeroSpades-style
 * S-curve, which darkened already shaded voxel faces. Lift toward white
 * without a channel bias, then boost muted colors within channel headroom. */

/* Shared verbatim by the Core/GLES and legacy GLSL programs. */
#define COLOR_CORRECTION_GLSL \
        "uniform float pp_cc_enabled;\n" \
        "vec3 colorCorrect(vec3 c) {\n" \
        "    if(pp_cc_enabled < 0.5) return c;\n" \
        "    c = clamp(c, 0.0, 1.0);\n" \
        "    float peak = max(c.r, max(c.g, c.b));\n" \
        "    c *= 1.0 + 0.24 * (1.0 - peak);\n" \
        "    float lo = min(c.r, min(c.g, c.b));\n" \
        "    float hi = max(c.r, max(c.g, c.b));\n" \
        "    float y = dot(c, vec3(0.299, 0.587, 0.114));\n" \
        "    float boost = 0.12 * (1.0 - (hi - lo));\n" \
        "    boost = min(boost, min(lo / max(y - lo, 0.001), (1.0 - hi) / max(hi - y, 0.001)));\n" \
        "    return clamp(c + (c - vec3(y)) * boost, 0.0, 1.0);\n" \
        "}\n"

/* Optional Vibrant Colors grade. This is deliberately part of the existing
 * full-screen post-process pass: no extra framebuffer, texture read or draw
 * call. A muted colour receives more chroma than an already saturated one,
 * while a very gentle S-curve removes the milky look without crushing dark
 * voxel faces. The chroma boost is limited by the colour's headroom, so a
 * bright colour is pushed towards - never past - its gamut and keeps its
 * hue. The uniform branch costs almost nothing when the option is off, and
 * the option alone does not enable any other visual effect.
 *
 * The boost is vibrance, not saturation: it falls off with the SQUARE of the
 * colour's own chroma, so a washed-out colour gains a lot and an already
 * vivid one is barely touched.
 *
 * REMARK: no comment may be put INSIDE this macro. The preprocessor splices
 * the lines before it removes comments, so a comment here becomes part of the
 * GLSL string and the shader stops compiling. */
#define VIBRANT_COLORS_GLSL \
        "uniform float pp_vibrant_colors;\n" \
        "vec3 vibrantColors(vec3 c) {\n" \
        "    if(pp_vibrant_colors < 0.5) return c;\n" \
        "    c = clamp(c, 0.0, 1.0);\n" \
        "    vec3 curve = c * c * (3.0 - 2.0 * c);\n" \
        "    c = mix(c, curve, 0.16);\n" \
        "    float lo = min(c.r, min(c.g, c.b));\n" \
        "    float hi = max(c.r, max(c.g, c.b));\n" \
        "    float y = dot(c, vec3(0.299, 0.587, 0.114));\n" \
        "    float fade = 1.0 - (hi - lo);\n" \
        "    float boost = 0.75 * fade * fade;\n" \
        "    boost = min(boost, min(lo / max(y - lo, 0.001), (1.0 - hi) / max(hi - y, 0.001)));\n" \
        "    return clamp(c + (c - vec3(y)) * boost, 0.0, 1.0);\n" \
        "}\n"

#endif
