#version 450
#extension GL_EXT_nonuniform_qualifier : require
layout(set = 0, binding = 1) readonly buffer storage_block { vec4 color; } storage_buffers[];
layout(set = 0, binding = 2) uniform texture2D textures[];
layout(set = 0, binding = 4) uniform sampler samplers[];
layout(push_constant) uniform constants { uint storage; uint texture; uint sampler_index; uint pad; } pc;
layout(location = 0) out vec4 out_color;
void main() {
    vec4 t = texelFetch(sampler2D(textures[pc.texture], samplers[pc.sampler_index]), ivec2(gl_FragCoord.xy), 0);
    out_color = storage_buffers[pc.storage].color + t;
}
