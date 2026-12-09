// Decoding of Elite Dangerous' per-view camera constant buffer (cb1).
// Layout: docs/reverse-engineering.md, section 1.
//
// Live, only some registers are written on each Map (WRITE_DISCARD): the
// camera block at the end of the buffer is, c189-c199 are not (zero in game;
// RenderDoc shows stale values there). So everything is derived from the
// viewProj, forward and position registers below.
//
// The game update "Law & Disorder" (2026-12-09) moved this block down by one register
// (viewProj c270-c273 -> c269-c272, position c275 -> c274).

#pragma once

#include <cstddef>
#include <cstdint>

namespace edaa
{
    // Float4 register indices inside the camera buffer.
    namespace reg
    {
        constexpr int view_proj = 269; // c269-c272, view currently drawn
        constexpr int camera_forward = 273; // float3
        constexpr int camera_pos = 274; // float3
        constexpr int count = 275; // registers declared by the game's shaders

        // Registers shown by the diagnostics (dump, overlay): the camera block.
        constexpr int diag_first = 266;
        constexpr int diag_count = 11;
    }

    // Smallest buffer that can hold the camera layout.
    constexpr size_t camera_buffer_min_size = reg::count * 16;

    enum class view_kind
    {
        none, // not a camera buffer update
        perspective, // reverse-Z infinite perspective (main camera, spot shadows, probes, HUD...)
        orthographic, // sun shadow cascades
    };

    const char* to_string(view_kind kind);

    struct camera_info
    {
        view_kind kind = view_kind::none;
        const char* reason = "not decoded"; // why this kind was chosen

        // Derived from the viewProj = rotation * projection (perspective only)
        float sx = 0, sy = 0; // lengths of the x/y columns
        float w_length = 0; // length of the w column (1 for a perspective viewProj)
        float near_plane = 0; // row 3 .z
        float vfov_deg = 0, aspect = 0;
        float forward[3] = {}; // w column = camera forward
        // Off-centre projection terms: x/y columns along the forward axis. Zero
        // in game (the jitter goes through the viewport); non-zero for the tiles
        // of a high-resolution screenshot (Alt+F10) and some small views.
        float off_center[2] = {};

        float camera_pos[3] = {}; // reg::camera_pos
    };

    // Decodes a camera buffer update. 'regs' points to float4 registers.
    camera_info decode_camera(const float* regs);
}
