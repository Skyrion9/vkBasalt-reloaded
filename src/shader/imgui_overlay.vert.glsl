#version 450
// The same as the vertex shader of ImGui's Vulkan backend, see imgui_hdr_pipeline.hpp
layout(location = 0) in vec2 inPosition;
layout(location = 1) in vec2 inTexCoord;
layout(location = 2) in vec4 inColor;

layout(push_constant) uniform Transform
{
    vec2 scale;
    vec2 translate;
}
transform;

layout(location = 0) out vec4 color;
layout(location = 1) out vec2 texCoord;

void main()
{
    color       = inColor;
    texCoord    = inTexCoord;
    gl_Position = vec4(inPosition * transform.scale + transform.translate, 0.0, 1.0);
}
