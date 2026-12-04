#version 450
layout(location = 0) in vec4 diffuse;
layout(location = 1) in vec4 specular;
layout(location = 2) in vec3 in_uv0;
layout(location = 3) in vec3 in_uv1;
layout(location = 0) out vec4 result;
layout(set = 2, binding = 0) uniform sampler2D t0;
layout(set = 2, binding = 1) uniform sampler2D t1;
layout(set = 3, binding = 0, std140) uniform FragU {
	ivec4 colorop, colorarg1, colorarg2, alphaop, alphaarg1, alphaarg2, border, misc;
	vec4 alpharef, fogColor, tfactor;
} u;

vec4 bordered(vec4 texel, vec2 uv, int border) {
	bool outside = ((border & 1) != 0 && (uv.x < 0.0 || uv.x > 1.0)) || ((border & 2) != 0 && (uv.y < 0.0 || uv.y > 1.0));
	return outside ? vec4(0.0) : texel;
}

vec4 arg(int a, vec4 current, vec4 tex) {
	vec4 r;
	switch (a & 0xF) {
	case 0: r = diffuse; break;
	case 1: r = current; break;
	case 2: r = tex; break;
	case 3: r = u.tfactor; break;
	case 4: r = specular; break;
	default: r = current; break;
	}
	if ((a & 0x10) != 0) r = 1.0 - r;
	if ((a & 0x20) != 0) r = vec4(r.a);
	return r;
}

vec4 sat(vec4 v) { return clamp(v, 0.0, 1.0); }

vec4 op(int o, vec4 a1, vec4 a2, vec4 current, vec4 tex) {
	switch (o) {
	case 2: return a1;
	case 3: return a2;
	case 4: return a1 * a2;
	case 5: return sat(a1 * a2 * 2.0);
	case 6: return sat(a1 * a2 * 4.0);
	case 7: return sat(a1 + a2);
	case 8: return sat(a1 + a2 - 0.5);
	case 9: return sat((a1 + a2 - 0.5) * 2.0);
	case 10: return sat(a1 - a2);
	case 11: return sat(a1 + a2 - a1 * a2);
	case 12: return mix(a2, a1, diffuse.a);
	case 13: return mix(a2, a1, tex.a);
	case 14: return mix(a2, a1, u.tfactor.a);
	case 15: return sat(a1 + a2 * (1.0 - tex.a));
	case 16: return mix(a2, a1, current.a);
	case 18: return sat(vec4(a1.rgb + a1.a * a2.rgb, a1.a));
	case 19: return sat(vec4(a1.rgb * a2.rgb + a1.a, a1.a));
	case 24: return vec4(clamp(dot(a1.rgb - 0.5, a2.rgb - 0.5) * 4.0, 0.0, 1.0));
	default: return a1;
	}
}

void main() {
	vec2 uv0 = in_uv0.xy / in_uv0.z, uv1 = in_uv1.xy / in_uv1.z;
	vec4 tex0 = (u.misc.x & 1) != 0 ? bordered(texture(t0, uv0), uv0, u.border.x) : vec4(1.0);
	vec4 tex1 = (u.misc.x & 2) != 0 ? bordered(texture(t1, uv1), uv1, u.border.y) : vec4(1.0);
	vec4 current = diffuse;
	for (int s = 0; s < 2; s++) {
		int cop = u.colorop[s];
		if (cop <= 1) break;
		vec4 tex = s == 0 ? tex0 : tex1;
		vec4 c1 = arg(u.colorarg1[s], current, tex);
		vec4 c2 = arg(u.colorarg2[s], current, tex);
		vec3 rgb = op(cop, c1, c2, current, tex).rgb;
		float alpha = current.a;
		int aop = u.alphaop[s];
		if (aop > 1) {
			vec4 a1 = arg(u.alphaarg1[s], current, tex);
			vec4 a2 = arg(u.alphaarg2[s], current, tex);
			alpha = op(aop, a1, a2, current, tex).a;
		}
		current = vec4(rgb, alpha);
	}
	if (u.misc.w != 0) current.rgb = clamp(current.rgb + specular.rgb, 0.0, 1.0);
	float a = current.a, ref = u.alpharef.x;
	bool pass = true;
	switch (u.misc.y) {
	case 1: pass = false; break;
	case 2: pass = a < ref; break;
	case 3: pass = a == ref; break;
	case 4: pass = a <= ref; break;
	case 5: pass = a > ref; break;
	case 6: pass = a != ref; break;
	case 7: pass = a >= ref; break;
	default: pass = true; break;
	}
	if (!pass) discard;
	if (u.misc.z != 0) current.rgb = mix(u.fogColor.rgb, current.rgb, specular.a);
	result = current;
}
