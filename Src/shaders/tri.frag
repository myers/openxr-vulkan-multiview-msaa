#version 450

layout(location = 0) in vec3 fragNormal;
layout(location = 1) in vec3 fragColor;

layout(location = 0) out vec4 outColor;

void main() {
    vec3 lightDir = normalize(vec3(1.0, -1.0, -1.0));
    float diffuse = clamp(dot(fragNormal, -lightDir), 0.0, 1.0);
    vec3 ambient = vec3(0.07, 0.05, 0.1);
    outColor = vec4(ambient + fragColor * diffuse, 1.0);
}
