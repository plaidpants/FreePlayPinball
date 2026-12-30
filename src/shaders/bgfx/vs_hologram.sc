// license:GPLv3+

$input a_position, a_normal, a_texcoord0
$output v_texcoord0, v_color0

// Light copy of a table, see Hologram (stereo only). The normal holds: index of the lamp, brightness, 1 to be moved towards the viewer

#include "common.sh"

uniform mat4 matWorld;
uniform mat4 matRotViewProj[2];
uniform vec4 cameraPosWorld[2];
uniform vec4 hologramLamps[129]; // The last one holds the distance to move towards the viewer in x

void main()
{
	gl_Layer = gl_InstanceID;
	vec3 wpos_rel = mul(matWorld, vec4(a_position, 1.0)).xyz - cameraPosWorld[gl_InstanceID].xyz;
	wpos_rel *= max(0.5, 1.0 - a_normal.z * hologramLamps[128].x / max(length(wpos_rel), 0.001)); // Same place on the screen, but closer
	gl_Position = mul(matRotViewProj[gl_InstanceID], vec4(wpos_rel, 1.0));
	v_texcoord0 = a_texcoord0;
	const vec4 lamp = hologramLamps[int(a_normal.x + 0.5)];
	v_color0 = vec4(lamp.rgb * a_normal.y, lamp.a); // Alpha is the opacity, or how much is amplified for lights which do so
}
