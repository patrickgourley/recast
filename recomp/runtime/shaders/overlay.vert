#version 450
struct Quad { vec4 rect; vec4 uv; vec4 color; };
layout(set = 1, binding = 0, std140) uniform OverlayU { Quad q[16]; } u;
layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 color;
void main() {
	Quad q = u.q[gl_VertexIndex / 6];
	int c = gl_VertexIndex % 6;
	vec2 t = vec2((c == 1 || c == 2 || c == 4) ? 1.0 : 0.0, (c == 2 || c == 4 || c == 5) ? 1.0 : 0.0);
	gl_Position = vec4(mix(q.rect.xy, q.rect.zw, t), 0.0, 1.0);
	uv = mix(q.uv.xy, q.uv.zw, t);
	color = q.color;
}
