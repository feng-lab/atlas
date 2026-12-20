uniform vec4 color1;
#ifndef UNIFORM
uniform vec4 color2;
uniform vec4 gradient_pixels; // full viewport origin and reciprocal extent
#endif

void fragment_func(out vec4 fragColor, out float fragDepth)
{
#ifdef UNIFORM
  fragColor = color1;
#else
  // Recover the full-image pixel center before normalizing. Normalizing
  // within each tile first can round the same gradient to different colors.
  vec2 uv = (gl_FragCoord.xy - gradient_pixels.xy) * gradient_pixels.zw;
#if defined(GRADIENT_LEFT_TO_RIGHT)
  fragColor = mix(color1, color2, uv.x);
#elif defined(GRADIENT_RIGHT_TO_LEFT)
  fragColor = mix(color2, color1, uv.x);
#elif defined(GRADIENT_TOP_TO_BOTTOM)
  fragColor = mix(color2, color1, uv.y);
#elif defined(GRADIENT_BOTTOM_TO_TOP)
  fragColor = mix(color1, color2, uv.y);
#endif
#endif
  fragDepth = gl_FragCoord.z;
}
