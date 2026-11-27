#version 450
// [arplace] flat, premultiplied colour (the eye images are premultiplied for the compositor)
layout(location = 0) out vec4 outColor;
layout(push_constant) uniform PMark { mat4 vp; vec4 color; } p;
void main() { outColor = vec4(p.color.rgb * p.color.a, p.color.a); }
