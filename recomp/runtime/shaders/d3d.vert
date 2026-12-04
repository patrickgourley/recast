#version 450
layout(location = 0) in vec4 pos;
layout(location = 1) in vec4 diffuse;
layout(location = 2) in vec4 specular;
layout(location = 3) in vec3 uv0;
layout(location = 4) in vec3 uv1;
layout(location = 0) out vec4 o_diffuse;
layout(location = 1) out vec4 o_specular;
layout(location = 2) out vec3 o_uv0;
layout(location = 3) out vec3 o_uv1;
void main() {
	gl_Position = pos;
	o_diffuse = diffuse.bgra;
	o_specular = specular.bgra;
	o_uv0 = uv0;
	o_uv1 = uv1;
}
