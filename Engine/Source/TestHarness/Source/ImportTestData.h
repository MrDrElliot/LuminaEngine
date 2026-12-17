#pragma once

namespace Lumina::TestUtil
{
    // Two triangles, Prop two meters tall and Prop_noimp, which the default skip patterns drop.
    constexpr const char* kTwoPropsGLTF = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],"nodes":[{"name":"Prop","mesh":0},{"name":"Prop_noimp","mesh":1}],"meshes":[{"name":"Prop","primitives":[{"attributes":{"POSITION":0},"indices":2}]},{"name":"Prop_noimp","primitives":[{"attributes":{"POSITION":1},"indices":2}]}],"buffers":[{"byteLength":80,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAAABAQAAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAA="}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},{"buffer":0,"byteOffset":72,"byteLength":6}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,2,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[3,1,0]},{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}]})";
}
