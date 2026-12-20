//--------------------------------------------------------------------------------------
// Order Independent Transparency with Dual Depth Peeling
//
// Author: Louis Bavoil
// Email: sdkfeedback@nvidia.com
//
// Copyright (c) NVIDIA Corporation. All rights reserved.
//--------------------------------------------------------------------------------------

#ifdef USE_RECT_TEX
#if GLSL_VERSION >= 140
#define texture2DRect texture
#else
#extension GL_ARB_texture_rectangle : enable
#endif
uniform sampler2DRect TempTex;
uniform sampler2DRect RemainingDepthTex;
#else
uniform sampler2D TempTex;
uniform sampler2D RemainingDepthTex;
uniform vec2 screen_dim_RCP;
#endif

#if GLSL_VERSION >= 330
layout(location = 0) out vec4 FragData0;
#elif GLSL_VERSION >= 130
out vec4 FragData0;  // call glBindFragDataLocation before linking
#else
#define FragData0 gl_FragData[0]
#endif

#if GLSL_VERSION < 130
#define texture texture2D
#endif

void main(void)
{
	#ifdef USE_RECT_TEX
	FragData0 = texture2DRect(TempTex, gl_FragCoord.xy);
	float remainingDepth = texture2DRect(RemainingDepthTex, gl_FragCoord.xy).y;
	#else
	vec2 uv = gl_FragCoord.xy * screen_dim_RCP;
	FragData0 = texture(TempTex, uv);
	float remainingDepth = texture(RemainingDepthTex, uv).y;
	#endif
	// Keep the occlusion query alive while the new depth interval contains
	// interior fragments, even if this pass has no back color to blend.
	if (FragData0.a == 0.0) {
		if (remainingDepth < 0.0) discard;
		FragData0 = vec4(0.0);
	}
}
