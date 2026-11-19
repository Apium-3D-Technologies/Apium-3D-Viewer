#version 440

layout(location = 0) in vec3 worldPosition;
layout(location = 1) in vec3 modelColor;
layout(location = 0) out vec4 pixel;

layout(std140, binding = 0) uniform Scene {
    mat4 mvp;
    mat4 world;
    vec4 light;
    vec4 view;
    vec4 plane;
    vec4 tint;
    vec4 options;
} scene;

void main() {
    vec3 shadeColor = scene.tint.x < 0.0 ? modelColor : scene.tint.rgb;
    if (scene.options.x > 0.5) {
        vec3 normal = normalize(cross(dFdx(worldPosition), dFdy(worldPosition)));
        float shade = clamp(0.41 + 0.62 * abs(dot(normal, scene.light.xyz))
                            + 0.15 * abs(dot(normal, scene.view.xyz)), 0.18, 1.0);
        shadeColor *= shade;
    }
    if (dot(scene.plane, vec4(worldPosition, 1.0)) > scene.options.y)
        discard;
    pixel = vec4(shadeColor, scene.tint.a);
}
