#version 440

layout(location = 0) in vec3 worldPosition;
layout(location = 1) in vec3 modelColor;
layout(location = 2) in vec2 texcoord;
layout(binding = 1) uniform sampler2D diffuseMap;
layout(location = 0) out vec4 pixel;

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
    if (scene.options.x == -1.0 && mod(modelColor.r, 11.0) > 7.0)
        discard;
    vec3 shadeColor = scene.tint.x < 0.0 ? modelColor : scene.tint.rgb;
    if (scene.options.x == -2.0 && dot(modelColor, vec3(0.2126, 0.7152, 0.0722)) >= 0.77)
        shadeColor = vec3(212.0, 4.0, 11.0) / 255.0;
    if (scene.options.x > 0.5) {
        if (scene.options.z > 0.5 && scene.tint.x < 0.0)
            shadeColor = texture(diffuseMap, texcoord).rgb;
        vec3 normal = normalize(cross(dFdx(worldPosition), dFdy(worldPosition)));
        if (dot(normal, scene.view.xyz) < 0.0)
            normal = -normal;
        float facing = max(dot(normal, scene.view.xyz), 0.0);
        float key = max(dot(normal, scene.light.xyz), 0.0);
        float shade = 0.38 + 0.17 * facing + 0.45 * key;
        vec3 halfway = normalize(scene.light.xyz + scene.view.xyz);
        float sheen = 0.09 * pow(max(dot(normal, halfway), 0.0), 16.0);
        if (scene.options.w > 0.5) {
            vec3 fill = normalize(scene.view.xyz - 0.75 * scene.light.xyz);
            float rim = pow(1.0 - facing, 3.0);
            shade = 0.24 + 0.52 * key + 0.22 * max(dot(normal, fill), 0.0) + 0.11 * rim;
            sheen = 0.16 * pow(max(dot(normal, halfway), 0.0), 36.0) + 0.08 * rim;
        }
        shadeColor = mix(shadeColor * shade, vec3(1.0), sheen);
    }
    if (dot(scene.plane, vec4(worldPosition, 1.0)) > scene.options.y)
        discard;
    pixel = vec4(shadeColor, scene.tint.a);
}
