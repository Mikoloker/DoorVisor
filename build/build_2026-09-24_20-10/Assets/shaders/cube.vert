#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;
layout(location = 2) in vec2 inUV;

// Push constant — самый простой способ передать небольшой блок данных
// (тут: одна матрица 4x4) в шейдер без создания uniform-буфера и дескрипторов.
// Обновляется прямо из command buffer перед каждым вызовом отрисовки.
layout(push_constant) uniform PushConstants {
    mat4 mvp; // Model * View * Projection, посчитанная на CPU в RenderSystem
} pc;

layout(location = 0) out vec3 fragColor;
layout(location = 1) out vec2 fragUV;

void main() {
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
    fragColor = inColor;
    fragUV = inUV;
}
