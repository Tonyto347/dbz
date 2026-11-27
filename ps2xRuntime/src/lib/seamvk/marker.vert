#version 450
// [arplace] the spawn-placement ray and marker, drawn straight into an eye image (game space -> that eye's clip space)
layout(location = 0) in vec3 inPos;
layout(push_constant) uniform PMark { mat4 vp; vec4 color; } p;
void main() { gl_Position = p.vp * vec4(inPos, 1.0); }
