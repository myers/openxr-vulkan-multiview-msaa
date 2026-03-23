#version 450

layout(location = 0) in vec4 clipPos;
layout(location = 1) in vec4 prevClipPos;

layout(location = 0) out vec4 outMotionVector;

void main() {
    // Output NDC-space motion vector (current - previous)
    outMotionVector = clipPos / clipPos.w - prevClipPos / prevClipPos.w;
}
