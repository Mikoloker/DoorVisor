#version 450

layout(location = 0) in vec3 fragColor;
layout(location = 1) in vec2 fragUV;

layout(set = 0, binding = 0) uniform sampler2D texSampler;

layout(location = 0) out vec4 outColor;

void main() {
    // Цвет вершины (из материала модели или дефолтный серый) умножается на
    // цвет текстуры. Для теста сейчас подключена процедурная шахматная
    // текстура — по её узору сразу видно, легла ли UV-развёртка правильно.
    vec4 texColor = texture(texSampler, fragUV);
    outColor = vec4(fragColor, 1.0) * texColor;
}
