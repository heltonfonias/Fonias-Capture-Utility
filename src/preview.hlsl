struct Vertex {
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

Vertex PreviewVertex(uint index : SV_VertexID) {
    // One triangle covers the viewport without a seam through the image.
    Vertex vertex;
    vertex.uv = float2((index << 1) & 2, index & 2);
    vertex.position = float4(vertex.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return vertex;
}

Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
SamplerState linearClamp : register(s0);

float4 PreviewPixel(Vertex vertex) : SV_TARGET {
    uint width, height;
    luma.GetDimensions(width, height);
    float y = (luma.Sample(linearClamp, vertex.uv) - 16.0 / 255.0) * (255.0 / 219.0);
    float2 uv = chroma.Sample(linearClamp, vertex.uv) - 128.0 / 255.0;
    // Use the same limited-range BT.709 / BT.601 conversion as the software preview.
    float3 u = height >= 720 ? float3(0, -0.21325, 2.1124) : float3(0, -0.39176, 2.0172);
    float3 v = height >= 720 ? float3(1.79274, -0.53291, 0) : float3(1.59603, -0.81297, 0);
    return float4(y + uv.x * u + uv.y * v, 1);
}
