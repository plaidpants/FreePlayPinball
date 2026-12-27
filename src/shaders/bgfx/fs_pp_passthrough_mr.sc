// license:GPLv3+

$input v_texcoord0, v_eye

#include "common.sh"

// Mixed reality for headsets which show the real room behind the image (premultiplied alpha), unlike fs_pp_passthrough which is made for color keying.
// With OCCLUSION, real objects in front of the table hide it, using the depth of the real room which is measured by the headset.

SAMPLER2DSTEREO(tex_fb_unfiltered, 0); // Framebuffer (unfiltered)
SAMPLER2DSTEREO(tex_depth,         4); // DepthBuffer

#ifdef OCCLUSION
SAMPLER2DARRAY(tex_ao_dither,      5); // Depth of the real room, one layer per eye. Its first line is at the bottom
#define tex_room_depth tex_ao_dither
uniform mat4 matProjInv[2]; // From clip space to: position in the room depth image * distance, 1 / scale, distance (homogeneous)
#define matClipToRoom matProjInv
uniform vec4 w_h_height; // 1 / near, (1 - near / far) / near, width, height of the room depth image

// How much of a point at the given distance is seen beside or in front of the real objects of a pixel of the room depth image
float visibility(const vec2 texel, const float dist, const float layer)
{
	const vec2 pos = clamp(texel, vec2_splat(0.0), w_h_height.zw - vec2_splat(1.0));
	const float d = texture2DArrayLod(tex_room_depth, vec3((pos + vec2_splat(0.5)) / w_h_height.zw, layer), 0.0).x;
	if (d <= 0.0)
		return 1.0; // Not measured
	const float invRoom = w_h_height.x - d * w_h_height.y; // 1 / distance of the real object
	// The measure is not exact (more so far away): something standing on a real surface must not be hidden by it
	const float margin = 0.03 + 0.02 * dist;
	return smoothstep(-2.0 * margin, -margin, 1.0 / max(invRoom, 0.0001) - dist);
}
#endif

void main()
{
	vec3 color = texStereoNoLod(tex_fb_unfiltered, v_texcoord0).rgb;
	const float depth = texStereoNoLod(tex_depth, v_texcoord0).x;
	if (depth == 1.0)
	{
		// Nothing solid: glow of the lamps, which is light added to the room. Bright parts are kept opaque (images drawn without depth)
		const float m = saturate(max(color.r, max(color.g, color.b)));
		gl_FragColor = vec4(color, m * m);
	}
	else
	{
		float alpha = 1.0;
		#ifdef OCCLUSION
			const vec4 pos = mul(matClipToRoom[int(round(v_eye))], vec4(v_texcoord0.x * 2.0 - 1.0, 1.0 - v_texcoord0.y * 2.0, depth, 1.0));
			const vec2 uv = pos.xy / pos.w;
			if (uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0) // Otherwise not seen by the depth cameras
			{
				const float dist = pos.w / pos.z;
				const vec2 texel = uv * w_h_height.zw - vec2_splat(0.5);
				const vec2 base = floor(texel);
				const vec2 f = texel - base;
				alpha = mix(mix(visibility(base, dist, v_eye), visibility(base + vec2(1.0, 0.0), dist, v_eye), f.x),
				            mix(visibility(base + vec2(0.0, 1.0), dist, v_eye), visibility(base + vec2(1.0, 1.0), dist, v_eye), f.x), f.y);
			}
		#endif
		gl_FragColor = vec4(color * alpha, alpha);
	}
}
