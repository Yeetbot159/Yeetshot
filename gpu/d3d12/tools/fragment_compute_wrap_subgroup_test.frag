#version 450

#extension GL_KHR_shader_subgroup_ballot : enable
#extension GL_KHR_shader_subgroup_shuffle : enable

layout(location = 0) in vec4 attr;
layout(location = 0) out vec4 color;

void main() {
    uvec4 ballot = subgroupBallot(attr.x > 0.0);
    float shuffled = subgroupShuffle(attr.y, 1);
    uint ushuffled = subgroupShuffle(uint(attr.z), 1);
    color = vec4(float(ballot.x), shuffled + float(ushuffled), attr.z, 1.0);
}
