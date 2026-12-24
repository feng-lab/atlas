//--------------------------------------------------------------------------------------
// Order Independent Transparency with Dual Depth Peeling
//
// Author: Louis Bavoil
// Email: sdkfeedback@nvidia.com
//
// Copyright (c) NVIDIA Corporation. All rights reserved.
//--------------------------------------------------------------------------------------

//#extension ARB_draw_buffers : require

#ifdef USE_RECT_TEX
#if GLSL_VERSION >= 140
#define texture2DRect texture
#else
#extension GL_ARB_texture_rectangle : enable
#endif
uniform sampler2DRect DepthBlenderTex;
uniform sampler2DRect FrontBlenderTex;
#else
uniform sampler2D DepthBlenderTex;
uniform sampler2D FrontBlenderTex;
uniform vec2 screen_dim_RCP;
#endif

#if GLSL_VERSION >= 330
layout(location = 0) out vec4 FragData0;
layout(location = 1) out vec4 FragData1;
layout(location = 2) out vec4 FragData2;
#elif GLSL_VERSION >= 130
out vec4 FragData0;
out vec4 FragData1;
out vec4 FragData2;  // call glBindFragDataLocation before linking
#else
#define FragData0 gl_FragData[0]
#define FragData1 gl_FragData[1]
#define FragData2 gl_FragData[2]
#endif

#define MAX_DEPTH 1.0

#if GLSL_VERSION < 130
#define texture texture2D
#endif

#ifdef ATLAS_MESH_FRAGMENT
void mesh_fragment(bool shade, out vec4 fragColor, out float fragDepth);
#else
void fragment_func(out vec4 fragColor, out float fragDepth);
#endif

void main(void)
{
	float fragDepth;
	vec4 color;
#ifndef ATLAS_MESH_FRAGMENT
	fragment_func(color, fragDepth);
#ifndef ATLAS_DISABLE_FRAG_DEPTH_WRITE
	gl_FragDepth = fragDepth;
#endif
#endif

	#ifdef USE_RECT_TEX
	vec2 depthBlender = texture2DRect(DepthBlenderTex, gl_FragCoord.xy).xy;
	vec4 forwardTemp = texture2DRect(FrontBlenderTex, gl_FragCoord.xy);
	#else
	vec2 depthBlender = texture(DepthBlenderTex, gl_FragCoord.xy * screen_dim_RCP).xy;
	vec4 forwardTemp = texture(FrontBlenderTex, gl_FragCoord.xy * screen_dim_RCP);
	#endif

	// Keep one exit. With early returns, Apple OpenGL can drop all
	// contributions from analytic SWC primitives in the first peel.
	FragData0.xy = vec2(-MAX_DEPTH);
	FragData1 = forwardTemp;
	FragData2 = vec4(0.0);

	float nearestDepth = -depthBlender.x;
	float farthestDepth = depthBlender.y;
#ifdef ATLAS_MESH_FRAGMENT
	// Mesh depth is known before shading. Only the endpoints consume color.
	mesh_fragment(gl_FragCoord.z == nearestDepth || gl_FragCoord.z == farthestDepth, color, fragDepth);
#endif
	if (fragDepth >= nearestDepth && fragDepth <= farthestDepth) {
		if (fragDepth > nearestDepth && fragDepth < farthestDepth) {
			// Interior fragments participate in the next peel.
			FragData0.xy = vec2(-fragDepth, fragDepth);
		} else if (fragDepth == nearestDepth) {
			// A single remaining layer contributes only to the front.
			FragData1 = forwardTemp + (1.0 - forwardTemp.a) * color;
		} else {
			FragData2 = color;
		}
	}
}
