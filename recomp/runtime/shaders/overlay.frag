#version 450
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 color;
layout(location = 0) out vec4 result;
layout(set = 2, binding = 0) uniform sampler2D t;
void main() {
	vec4 c = texture(t, uv) * color;
	result = vec4(c.rgb * c.a, c.a);
}
