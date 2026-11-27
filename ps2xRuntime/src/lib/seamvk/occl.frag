#version 450
// [arocc] depth only (the pass's colour write mask is 0)
layout(location = 0) out vec4 outColor;
// (PS2X_AR_OCCLDEBUG=1 turns the colour writes on: the scan shows as a green veil over the real room, for checking the
//  alignment; alpha 0x40 is 0.5 coverage after the eye pass doubles GS alpha)
void main() { outColor = vec4(0.0, 0.55, 0.15, 0.25); }
