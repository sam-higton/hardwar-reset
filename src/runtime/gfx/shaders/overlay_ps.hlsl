// Lays the game's own 2D drawing (HUD, text, menus) over the frame, pixel for pixel.
// Pixels the game did not write still hold the fill value (top byte FF) and are skipped.
Texture2D tex0 : register(t0);

float4 main(float4 pos : SV_Position) : SV_Target {
    float4 t = tex0.Load(int3(int2(pos.xy), 0));
    if (t.a > 0.5) discard;
    return float4(t.rgb, 1.0);
}
