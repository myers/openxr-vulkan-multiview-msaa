#version 450
#extension GL_EXT_multiview : enable

layout(binding = 0) uniform ViewProjection {
    mat4 matrices[2];
} viewProjection;

layout(push_constant) uniform PushConstants {
    mat4 worldMatrix;
} push;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;

layout(location = 0) out vec3 fragNormal;
layout(location = 1) out vec3 fragColor;

void main() {
    vec4 worldPos = push.worldMatrix * vec4(inPosition, 1.0);
    gl_Position = viewProjection.matrices[gl_ViewIndex] * worldPos;
    fragNormal = normalize(mat3(push.worldMatrix) * inNormal);
    fragColor = inColor;
}
