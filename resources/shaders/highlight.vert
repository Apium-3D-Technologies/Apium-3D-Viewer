#version 440

layout(location = 0) in vec3 segmentStart;
layout(location = 1) in vec3 segmentEnd;
layout(location = 2) in vec2 corner;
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
    texcoord = vec2(0.0);
    vec4 start = scene.mvp * vec4(segmentStart, 1.0);
    vec4 end = scene.mvp * vec4(segmentEnd, 1.0);
    vec2 thickness = scene.options.zw;
    vec2 tangent = (end.xy / end.w - start.xy / start.w) / thickness;
    float lengthXY = length(tangent);
    vec2 across = lengthXY > 0.00001 ? vec2(-tangent.y, tangent.x) / lengthXY : vec2(0.0);
    gl_Position = mix(start, end, corner.x);
    gl_Position.xy += across * thickness * corner.y * gl_Position.w;
    worldPosition = mix(segmentStart, segmentEnd, corner.x);
    modelColor = vec3(corner.x * lengthXY * scene.surface.w * 0.5, 0.0, 0.0);
}
