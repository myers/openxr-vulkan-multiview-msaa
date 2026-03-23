#version 450
#extension GL_EXT_multiview : enable

layout(binding = 0) uniform ViewProjection {
    mat4 matrices[2];
} vp;

layout(binding = 1) uniform PrevViewProjection {
    mat4 matrices[2];
} prevVp;

layout(push_constant) uniform PushConstants {
    mat4 worldMatrix;      // current frame model matrix
    mat4 prevWorldMatrix;  // previous frame model matrix
} push;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;   // unused, matches Vertex layout
layout(location = 2) in vec3 inColor;    // unused, matches Vertex layout

layout(location = 0) out vec4 clipPos;
layout(location = 1) out vec4 prevClipPos;

void main() {
    clipPos = vp.matrices[gl_ViewIndex] * push.worldMatrix * vec4(inPosition, 1.0);
    prevClipPos = prevVp.matrices[gl_ViewIndex] * push.prevWorldMatrix * vec4(inPosition, 1.0);
    gl_Position = clipPos;
}
