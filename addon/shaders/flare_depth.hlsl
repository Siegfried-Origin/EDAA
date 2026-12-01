// Stable depth for the game's lens flare (docs/reverse-engineering.md section 10).
// The flare tests its light against the linear depth with 25 point taps. The
// jittered depth moves under those taps every frame, so the flare flickers.
// This pass accumulates the scene depth over the jitter phases (reverse-Z,
// reprojected with the motion vectors, clamped to the 3x3 neighbourhood) and
// writes it as the game's linear depth (near / z), bound to the flare only.
// Pixels an occluder covers in any jitter phase stay occluded: stable edges.

cbuffer flare_constants : register(b0)
{
    float4 render_size; // w, h, 1/w, 1/h
    float4 params; // x: near plane, y: history weight, z: reset (1 = no history)
};

Texture2D<float> scene_depth : register(t0); // reverse-Z, sky = 0
Texture2D<float2> motion_tex : register(t1); // previous UV - current UV
Texture2D<float> history_tex : register(t2); // last output (linear depth)

static const float far_linear = 1e17; // the game's clamp for the sky


float to_linear(float z)
{
    return z > 0 ? min(params.x / z, far_linear) : far_linear;
}


float to_reverse_z(float linear_depth)
{
    return linear_depth < far_linear ? params.x / linear_depth : 0;
}


float ps_flare_depth(float4 pos : SV_Position) : SV_Target
{
    const int2 p = int2(pos.xy);
    const int2 last = int2(render_size.xy) - 1;
    float z_min = 1, z_max = 0;

    // clang-format off: it puts the brace of an attributed loop on its own line.
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            const float d = scene_depth.Load(int3(clamp(p + int2(x, y), int2(0, 0), last), 0));
            z_min = min(z_min, d);
            z_max = max(z_max, d);
        }
    }
    // clang-format on

    const float current = scene_depth.Load(int3(p, 0));
    const float2 history_uv = (pos.xy * render_size.zw) + motion_tex.Load(int3(p, 0));

    if (params.z > 0 || any(history_uv < 0) || any(history_uv > 1)) {
        return to_linear(current);
    }

    // Nearest texel: a bilinear mix of sky and foreground depth means nothing.
    const int2 h = clamp(int2(history_uv * render_size.xy), int2(0, 0), last);
    const float history = clamp(to_reverse_z(history_tex.Load(int3(h, 0))), z_min, z_max);
    return to_linear(lerp(current, history, params.y));
}
