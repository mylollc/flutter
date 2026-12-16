// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COLOR_GLSL_
#define COLOR_GLSL_

#include <impeller/branching.glsl>
#include <impeller/types.glsl>

/// Convert a premultiplied color (a color which has its color components
/// multiplied with its alpha value) to an unpremultiplied color.
///
/// Returns (0, 0, 0, 0) if the alpha component is 0.
vec4 IPUnpremultiply(vec4 color) {
  if (color.a == 0) {
    return vec4(0);
  }
  return vec4(color.rgb / color.a, color.a);
}

/// Convert a premultiplied color (a color which has its color components
/// multiplied with its alpha value) to an unpremultiplied color.
///
/// Returns (0, 0, 0, 0) if the alpha component is 0.
f16vec4 IPHalfUnpremultiply(f16vec4 color) {
  if (color.a == 0.0hf) {
    return f16vec4(0.0hf);
  }
  return f16vec4(color.rgb / color.a, color.a);
}

/// Convert a premultiplied color (a color which has its color components
/// multiplied with its alpha value) to an opaque unpremultiplied color.
///
/// Different from `IPHalfUnpremultiply`, this function does not preserve the
/// opacity, but instead unpremultiplies the alpha channel as well.
///
/// Returns (0, 0, 0, 0) if the alpha component is 0.
f16vec4 IPHalfUnpremultiplyOpaque(f16vec4 color) {
  if (color.a == 0.0hf) {
    return f16vec4(0.0hf);
  }
  return color / color.a;
}

/// Convert an unpremultiplied color (a color which has its color components
/// separated from its alpha value) to a premultiplied color.
///
/// Returns (0, 0, 0, 0) if the alpha component is 0.
vec4 IPPremultiply(vec4 color) {
  return vec4(color.rgb * color.a, color.a);
}

/// Convert an unpremultiplied color (a color which has its color components
/// separated from its alpha value) to a premultiplied color.
///
/// Returns (0, 0, 0, 0) if the alpha component is 0.
f16vec4 IPHalfPremultiply(f16vec4 color) {
  return f16vec4(color.rgb * color.a, color.a);
}

/// Convert premultiplied texture pixels to the compositing space. Values of
/// source match impeller::ColorSpace. This branch is uniform across the draw:
/// the ordinary sRGB path skips the matrix and both transfer functions.
vec4 IPConvertTextureColor(vec4 sampled, float source) {
  const float kSRGB = 0.0;
  const float kDisplayP3 = 1.0;
  const float kLinearDisplayP3 = 2.0;
  if (source == kSRGB) {
    return sampled;
  }
  // Gamut conversion is linear. Decode gamma-encoded Display P3 first.
  highp vec3 rgb = IPUnpremultiply(sampled).rgb;
  if (source == kDisplayP3) {
    highp vec3 v = abs(rgb);
    rgb = sign(rgb) * mix(v / 12.92,
                          pow((v + 0.055) / 1.055, vec3(2.4)),
                          step(vec3(0.04045), v));
  }
  if (source == kDisplayP3 || source == kLinearDisplayP3) {
    // Linear Display P3 to linear sRGB, both with a D65 white point.
    rgb = vec3(dot(vec3(1.2249401, -0.2249402, 0.0), rgb),
               dot(vec3(-0.0420569, 1.0420571, 0.0), rgb),
               dot(vec3(-0.0196376, -0.0786507, 1.0982884), rgb));
  }
  // Extended sRGB uses the same signed transfer curve outside [0, 1].
  // Keep negative wide-gamut components and highlights above SDR white.
  highp vec3 v = abs(rgb);
  rgb = sign(rgb) * mix(12.92 * v,
                        1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055,
                        step(vec3(0.0031308), v));
  return IPPremultiply(vec4(rgb, sampled.a));
}

#endif
