#version 450
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 result;
layout(set = 2, binding = 0) uniform sampler2D t;
layout(set = 3, binding = 0, std140) uniform PresentU { vec4 ramp[256]; } u;
void main() {
	vec3 c = clamp(texture(t, uv).rgb, 0.0, 1.0) * 255.0;
	ivec3 i = ivec3(floor(c));
	ivec3 j = min(i + 1, ivec3(255));
	vec3 f = c - vec3(i);
	vec3 lo = vec3(u.ramp[i.r].r, u.ramp[i.g].g, u.ramp[i.b].b);
	vec3 hi = vec3(u.ramp[j.r].r, u.ramp[j.g].g, u.ramp[j.b].b);
	result = vec4(mix(lo, hi, f), 1.0);
}
