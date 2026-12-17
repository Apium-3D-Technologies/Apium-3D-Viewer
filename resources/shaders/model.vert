#version 440

layout(location = 0) in vec3 position;
layout(location = 1) in vec4 color;
layout(location = 2) in vec2 uv;
layout(location = 2) out vec2 texcoord;
layout(location = 0) out vec3 worldPosition;
layout(location = 1) out vec3 modelColor;

layout(std140, binding = 0) uniform Scene {
    mat4 mvp;
    mat4 world;
    vec4 light;
    vec4 view;
    vec4 plane;
    vec4 tint;
    vec4 options;
    vec4 surface;
} scene;

void main() {
    texcoord = uv;
    gl_Position = scene.mvp * vec4(position, 1.0);
    if (scene.options.x < 0.5)
        gl_Position.z -= 0.00001 * gl_Position.w;
    worldPosition = (scene.world * vec4(position, 1.0)).xyz;
    modelColor = mix(scene.surface.rgb, color.rgb, color.a * scene.surface.w);
}
