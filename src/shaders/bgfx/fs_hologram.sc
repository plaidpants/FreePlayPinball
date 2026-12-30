// license:GPLv3+

#ifdef METAL
$input v_texcoord0, v_color0, v_normal, v_worldPos
#else
$input v_texcoord0, v_color0
#endif

// Light copy of a table, see Hologram

#include "common.sh"

SAMPLER2D(tex_base_color, 0);
#ifdef METAL
SAMPLER2D(tex_env, 1);
uniform vec4 hologramLamps[129]; // The last one holds for metal parts: light without direction (y), brightness of the environment (z), height of its image (w)
#endif

#ifndef CUTOUT
EARLY_DEPTH_STENCIL
#endif
void main()
{
	const vec4 pixel = texture2D(tex_base_color, v_texcoord0);
	#if defined(CUTOUT)
		if (pixel.a < 0.5)
			discard;
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb, 1.0);
	#elif defined(METAL)
		// Same as DoEnvmapGlossy in material.sh. The environment is the one of the table which is played (its z axis being up)
		const vec3 V = normalize(v_worldPos);
		const vec3 R = reflect(V, normalize(v_normal));
		const float height = hologramLamps[128].w;
		const float mip = min(log2(height * sqrt(3.0)) - 0.5 * log2(exp2(10.0 * v_color0.a + 1.0) + 1.0), log2(height) - 1.0);
		const vec3 env = texture2DLod(tex_env, ray_to_equirectangular_uv(vec3(R.x, R.z, R.y)), mip).rgb;
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * (env * hologramLamps[128].z + vec3_splat(hologramLamps[128].y)), 1.0);
	#elif defined(GLOW)
		// Blended with dst' = dst * (1 - src) - src * srcAlpha, see fs_light.sc
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * (-pixel.a * v_color0.a), 1.0 / v_color0.a - 1.0);
	#elif defined(BLEND)
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * pixel.a, pixel.a * v_color0.a); // Premultiplied, light which is added having no opacity
	#else
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb, 1.0);
	#endif
}
