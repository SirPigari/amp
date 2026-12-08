#version 300 es
precision highp float;

layout(location = 0) in vec4 a_position;
layout(location = 1) in vec2 a_texcoord;

out vec2 vTexCoord;

void main()
{
    gl_Position = a_position;
    vTexCoord   = a_texcoord * 1.0001;
}
