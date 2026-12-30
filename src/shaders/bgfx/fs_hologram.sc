// license:GPLv3+

#ifdef LIT
$input v_texcoord0, v_color0, v_normal, v_worldPos
#else
$input v_texcoord0, v_color0
#endif

// Light copy of a table, see Hologram

#include "common.sh"

SAMPLER2D(tex_base_color, 0);

#ifdef LIT
SAMPLER2D(tex_env, 1);
SAMPLER2D(tex_diffuse_env, 2);
uniform vec4 hologramMaterials[129]; // See Hologram::Material. The last one holds the light which does not come from the environment (y), brightness of the environment (z), height of its image (w)

vec3 fresnel(const vec3 spec, const float LdotH, const float edge)
{
	const float f = 1.0 - LdotH;
	const float f2 = f * f;
	return spec + (vec3_splat(edge) - spec) * (f2 * f2 * f);
}

// Same as lightLoop in material.sh, with a single lamp above the table. The environment is the one of the table which is played (its z axis being up).
// 'base' is already multiplied by the opacity
vec3 shade(const vec3 base, const float opacity, const int id, const vec3 V, vec3 N)
{
	const vec4 gloss = hologramMaterials[id * 2];
	const vec4 coat = hologramMaterials[id * 2 + 1];
	const float flags = floor(coat.w);
	if (flags >= 2.0)
		return base;
	const bool isMetal = flags == 1.0;
	const float edge = isMetal ? 1.0 : (coat.w - flags) * (1.0 / 0.99);
	const float unlit = floor(gloss.w) * (1.0 / 63.0);
	const float power = exp2((gloss.w - floor(gloss.w)) * (10.0 / 0.99) + 1.0);
	const float other = hologramMaterials[128].y * (1.0 - unlit);
	const float envScale = hologramMaterials[128].z;
	const float height = hologramMaterials[128].w;
	float NdotV = dot(N, V);
	if (NdotV < 0.0)
	{
		N = -N;
		NdotV = -NdotV;
	}
	NdotV = min(NdotV, 1.0);
	const vec3 glossy = isMetal ? base : gloss.rgb * opacity;
	const float NdotL = max(N.y, 0.0);
	vec3 color = glossy * (0.4 * other) + base * (2.0 * unlit); // There are 2 lights, and each of them is replaced by the color of the part
	if (!isMetal)
		color += base * (texture2DLod(tex_diffuse_env, ray_to_equirectangular_uv(vec3(N.x, N.z, N.y)), 0.0).rgb * envScale + vec3_splat(other * (0.4 + 0.6 * NdotL)));
	const vec3 R = (2.0 * NdotV) * N - V;
	const vec2 uv = ray_to_equirectangular_uv(vec3(R.x, R.z, R.y));
	BRANCH if (max(glossy.r, max(glossy.g, glossy.b)) > 0.0)
	{
		if (NdotL > 0.0)
		{
			const vec3 H = normalize(V + vec3(0.0, 1.0, 0.0));
			const float LdotH = max(H.y, 0.1);
			color += fresnel(glossy, LdotH, edge * opacity) * (0.6 * other * (power + 1.0) / (8.0 * LdotH) * pow(max(dot(N, H), 0.0), power));
		}
		const float mip = min(log2(height * sqrt(3.0)) - 0.5 * log2(power + 1.0), log2(height) - 1.0);
		color += glossy * (texture2DLod(tex_env, uv, mip).rgb * envScale);
	}
	BRANCH if (max(coat.r, max(coat.g, coat.b)) > 0.0)
	{
		const vec3 w = fresnel(coat.rgb, NdotV, edge) * opacity;
		color = mix(color, texture2DLod(tex_env, uv, 0.0).rgb * envScale, w);
	}
	return color;
}
#endif

#if !defined(CUTOUT) && !defined(TRANSPARENT)
EARLY_DEPTH_STENCIL
#endif
void main()
{
	const vec4 pixel = texture2D(tex_base_color, v_texcoord0);
	#if defined(CUTOUT)
		if (pixel.a < 0.5)
			discard;
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb, 1.0);
	#elif defined(LIT)
		const int id = int(v_color0.a + 0.0005);
		#ifdef TRANSPARENT
			if (pixel.a < 0.02)
				discard; // It would hide what is under it
			const float opacity = saturate((v_color0.a - float(id)) * (1.0 / 0.998));
			gl_FragColor = vec4(shade(pixel.rgb * v_color0.rgb, opacity, id, -normalize(v_worldPos), normalize(v_normal)) * pixel.a, opacity * pixel.a);
		#else
			gl_FragColor = vec4(shade(pixel.rgb * v_color0.rgb, 1.0, id, -normalize(v_worldPos), normalize(v_normal)), 1.0);
		#endif
	#elif defined(GLOW)
		// Blended with dst' = dst * (1 - src) - src * srcAlpha, see fs_light.sc
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * (-pixel.a * v_color0.a), 1.0 / v_color0.a - 1.0);
	#elif defined(BLEND)
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * pixel.a, pixel.a * v_color0.a); // Premultiplied, light which is added having no opacity
	#else
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb, 1.0);
	#endif
}
