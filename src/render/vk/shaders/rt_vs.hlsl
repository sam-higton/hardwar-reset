// One triangle that covers the whole picture, from nothing but the vertex's number: the
// ray-traced passes work on every pixel and need no vertices or constants here.
float4 main(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}
