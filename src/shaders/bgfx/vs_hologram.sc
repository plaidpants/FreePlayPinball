// license:GPLv3+

$input a_position, a_normal, a_texcoord0
#ifdef LIT
$output v_texcoord0, v_color0, v_normal, v_worldPos
#else
$output v_texcoord0, v_color0
#endif

// Light copy of a table, see Hologram (stereo only). The normal holds: index of the lamp, brightness, 1 to be moved towards the viewer
// For parts which are lit: index of the lamp, index of the material + brightness / 256, direction of the surface

#include "common.sh"

uniform mat4 matWorld;
uniform mat4 matRotViewProj[2];
uniform vec4 cameraPosWorld[2];
uniform vec4 hologramLamps2[255]; // The following lamps
uniform vec4 hologramLamps[255]; // 255 is the highest size supported by shaderc. The last one holds the distance to move towards the viewer in x

void main()
{
	gl_Layer = gl_InstanceID;
	const int id = int(a_normal.x + 0.5);
	vec4 lamp;
	if (id < 254)
		lamp = hologramLamps[id];
	else
		lamp = hologramLamps2[id - 254];
	vec3 wpos_rel = mul(matWorld, vec4(a_position, 1.0)).xyz - cameraPosWorld[gl_InstanceID].xyz;
	v_texcoord0 = a_texcoord0;
#ifdef LIT
	vec2 o = vec2(mod(a_normal.z, 4096.0), floor(a_normal.z / 4096.0)) * (2.0 / 4095.0) - vec2_splat(1.0);
	vec3 n = vec3(o, 1.0 - abs(o.x) - abs(o.y));
	if (n.z < 0.0)
		n.xy = (vec2_splat(1.0) - abs(n.yx)) * vec2(n.x < 0.0 ? -1.0 : 1.0, n.y < 0.0 ? -1.0 : 1.0);
	v_normal = mul(matWorld, vec4(n, 0.0)).xyz;
	v_normal = normalize(v_normal);
	v_worldPos = wpos_rel;
	v_color0 = vec4(lamp.rgb * (fract(a_normal.y) * 256.0), floor(a_normal.y) + 0.998 * saturate(lamp.a)); // Index of the material + opacity
#else
	wpos_rel *= max(0.5, 1.0 - a_normal.z * hologramLamps[254].x / max(length(wpos_rel), 0.001)); // Same place on the screen, but closer
	v_color0 = vec4(lamp.rgb * a_normal.y, lamp.a); // Alpha is the opacity, or how much is amplified for lights which do so
#endif
	gl_Position = mul(matRotViewProj[gl_InstanceID], vec4(wpos_rel, 1.0));
	if (lamp.r + lamp.g + lamp.b <= 0.0) // Hidden
		gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
}
