// GPU time of EDAA's own passes, developer builds only (overlay: "EDAA GPU").
// EDAA_GPU_TIME(ctx, interval) times the rest of the enclosing scope with
// D3D11 timestamp queries on the game's immediate context. Results come back
// a few frames later (frames_in_flight) without stalling the CPU.

#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <d3d11.h>
#include <wrl/client.h>

namespace edaa::gpu_timing
{
    enum interval : int
    {
        motion, // motion vectors + vehicle mask
        flare, // stable lens flare depth
        aa, // EDAA TAA, DLAA or XeSS Native AA (XeSS: D3D12 work included, its fence wait is on the GPU)
        upscale, // end of the frame upscaling (EDAA TAA, DLSS or XeSS)
        count
    };

#if EDAA_DEVELOPER
    namespace detail
    {
        using Microsoft::WRL::ComPtr;

        // Query sets in flight: one is read when it is this many frames old.
        constexpr int frames_in_flight = 4;

        struct query_set
        {
            ComPtr<ID3D11Query> disjoint;
            ComPtr<ID3D11Query> begin[count], end[count];
            bool used[count] = {};
            bool active = false; // disjoint begun this frame
            bool pending = false; // disjoint ended, results not read yet
        };

        struct timer
        {
            std::mutex mutex;
            ID3D11Device* device = nullptr; // not owned
            query_set sets[frames_in_flight];
            int current = 0;
            float ms[count] = {};
            bool valid = false;
        };

        inline timer& get()
        {
            static timer t;
            return t;
        }


        inline bool create(ID3D11Device* device, timer& t)
        {
            if (t.device == device) {
                return true;
            }

            for (query_set& set : t.sets) {
                set = {};
            }

            t.device = nullptr;
            t.valid = false;
            D3D11_QUERY_DESC disjoint = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
            D3D11_QUERY_DESC stamp = { D3D11_QUERY_TIMESTAMP, 0 };

            for (query_set& set : t.sets) {
                if (FAILED(device->CreateQuery(&disjoint, &set.disjoint))) {
                    return false;
                }

                for (int i = 0; i < count; ++i) {
                    if (FAILED(device->CreateQuery(&stamp, &set.begin[i])) || FAILED(device->CreateQuery(&stamp, &set.end[i]))) {
                        return false;
                    }
                }
            }

            t.device = device;
            return true;
        }


        // Reads a finished set without waiting. False if the GPU has not reached it yet.
        inline bool read(ID3D11DeviceContext* ctx, query_set& set, float out[count])
        {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT info;

            if (ctx->GetData(set.disjoint.Get(), &info, sizeof(info), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
                return false;
            }

            for (int i = 0; i < count; ++i) {
                out[i] = 0.0f;
                UINT64 a = 0, b = 0;

                if (!set.used[i] || info.Disjoint || info.Frequency == 0) {
                    continue;
                }

                if (ctx->GetData(set.begin[i].Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                    ctx->GetData(set.end[i].Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
                    return false;
                }

                out[i] = b > a ? static_cast<float>(static_cast<double>(b - a) * 1000.0 / static_cast<double>(info.Frequency)) : 0.0f;
            }

            return true;
        }
    }


    // At Present, after the game's frame: closes this frame's set, reads the
    // oldest finished one and opens the next.
    inline void frame(ID3D11Device* device, ID3D11DeviceContext* ctx)
    {
        detail::timer& t = detail::get();
        const std::lock_guard<std::mutex> lock(t.mutex);

        if (!detail::create(device, t)) {
            return;
        }

        detail::query_set& done = t.sets[t.current];

        if (done.active) {
            ctx->End(done.disjoint.Get());
            done.active = false;
            done.pending = true;
        }

        t.current = (t.current + 1) % detail::frames_in_flight;
        detail::query_set& next = t.sets[t.current];

        // The oldest set comes round again: read it if the GPU is done, else drop it.
        if (next.pending) {
            float ms[count];

            if (detail::read(ctx, next, ms)) {
                std::copy(ms, ms + count, t.ms);
                t.valid = true;
            }

            next.pending = false;
        }

        std::fill(std::begin(next.used), std::end(next.used), false);
        ctx->Begin(next.disjoint.Get());
        next.active = true;
    }


    // Milliseconds per interval of the last frame read, false if none yet.
    inline bool results(float out[count])
    {
        detail::timer& t = detail::get();
        const std::lock_guard<std::mutex> lock(t.mutex);
        std::copy(t.ms, t.ms + count, out);
        return t.valid;
    }


    // Releases the queries (device destroyed).
    inline void release()
    {
        detail::timer& t = detail::get();
        const std::lock_guard<std::mutex> lock(t.mutex);

        for (detail::query_set& set : t.sets) {
            set = {};
        }

        t.device = nullptr;
        t.valid = false;
    }


    struct scope
    {
        ID3D11DeviceContext* ctx;
        interval which;
        ID3D11Query* end_query = nullptr;


        scope(ID3D11DeviceContext* context, interval i) : ctx(context), which(i)
        {
            detail::timer& t = detail::get();
            const std::lock_guard<std::mutex> lock(t.mutex);
            detail::query_set& set = t.sets[t.current];

            // Once per interval and frame, inside an open disjoint query only.
            if (!set.active || set.used[i]) {
                return;
            }

            set.used[i] = true;
            ctx->End(set.begin[i].Get());
            end_query = set.end[i].Get();
        }


        ~scope()
        {
            if (end_query != nullptr) {
                const std::lock_guard<std::mutex> lock(detail::get().mutex);
                ctx->End(end_query);
            }
        }
    };
#else
    inline void frame(ID3D11Device*, ID3D11DeviceContext*)
    {
    }


    inline bool results(float[count])
    {
        return false;
    }


    inline void release()
    {
    }
#endif
}

#if EDAA_DEVELOPER
#define EDAA_GPU_TIME(ctx, i) const edaa::gpu_timing::scope edaa_gpu_scope_##i((ctx), edaa::gpu_timing::i)
#else
#define EDAA_GPU_TIME(ctx, i) ((void)0)
#endif
