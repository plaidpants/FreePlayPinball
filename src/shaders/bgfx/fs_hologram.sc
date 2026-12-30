// license:GPLv3+

$input v_texcoord0, v_color0

// Light copy of a table, see Hologram

#include "common.sh"

SAMPLER2D(tex_base_color, 0);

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
	#elif defined(GLOW)
		// Blended with dst' = dst * (1 - src) - src * srcAlpha, see fs_light.sc
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * (-pixel.a * v_color0.a), 1.0 / v_color0.a - 1.0);
	#elif defined(BLEND)
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb * pixel.a, pixel.a * v_color0.a); // Premultiplied, light which is added having no opacity
	#else
		gl_FragColor = vec4(pixel.rgb * v_color0.rgb, 1.0);
	#endif
}
