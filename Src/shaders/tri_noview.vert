#version 450

layout(binding = 0) uniform ViewProjection {
    mat4 matrices[2];
} viewProjection;

layout(push_constant) uniform PushConstants {
    uint eyeIndex;
} push;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;

layout(location = 0) out vec3 fragColor;

void main() {
    gl_Position = viewProjection.matrices[push.eyeIndex] * vec4(inPosition, 1.0);
    fragColor = inColor;
}
