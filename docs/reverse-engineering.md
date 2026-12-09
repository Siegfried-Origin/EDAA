# Elite Dangerous Odyssey (DX11) - rendering reverse engineering

Findings for adding TAA (later XeSS/DLSS) to Elite Dangerous Odyssey.
Game build `2026.09.03.332841`, RenderDoc 1.46, DX11.

Sources: the seven RenderDoc captures in
`Documents\Elite Dangerous\project ED Screenshot\Hack\` (Coriolis, Freecam,
On Foot, Ship inside, Menu, Loading, Light distord) plus two pairs of
consecutive frames (`Cockpit turn-frame6427/6428`, `SRV-frame25785/25786`,
see section 5), analysed with the scripts in [`tools/`](../tools/README.md). Event ids (EID) below refer to
`Coriolis.rdc` unless stated otherwise. How the camera data was located is
explained step by step in [finding-camera-matrices.md](finding-camera-matrices.md).

Capture settings (from `Options\Graphics`): display 2560x1440,
`SSAAMultiplier=1.5` -> internal render size **3840x2160**, `AAMode=4`
(SMAA, see pass list), `FOV=58.67` (ship), `HumanoidFOV=56.25` (on foot),
`UpscalingQuality=0`, `StereoscopicMode=0`.

---

## 1. Camera constant buffer

> **Game update "Law & Disorder" (2026-12-09): the camera block moved down by one
> register.** Register numbers in this document come from the captures of
> September-November 2026. Since the update, every register from the viewProj
> on is one lower: viewProj `c269-c272` (was `c270-c273`), forward `c273`
> (was `c274`), position `c274` and `c275` (were `c275` and `c276`).
> Registers below `c269` were not re-checked. Found with the add-on's frame
> dump (Diagnostics > "Dump/trace next frame", also written by the developer
> capture Ctrl+Shift+C): every camera update failed the `(0, 0, near, 0)`
> test on `c273`, while the dump showed `c272 = (0, 0, 0.025, 0)` and
> `c273` = a unit vector equal to the w column of `c270-c271` (the forward
> vector). Shadow cascades showed the same shift (`c272 = (0, 0, 0.5, 1)`).
> The register numbers live in one place, `addon/src/camera.hpp`
> (`namespace reg`); the dump prints `c266-c276` so the next shift is easy
> to spot.


### 1.1 Where it is

One per-view constant buffer, bound as **`cb1` in VS, PS and CS**
(same D3D11 buffer for the whole frame: `#3476` in Coriolis, `#3466` in most
other captures). Shaders declare `cb1[276]` (4416 bytes) up to `cb1[333]`;
the buffer object itself is 64 KB, so data past the declared size is stale.

The buffer is **Map(WRITE_DISCARD)'d many times per frame**: once per shadow
view, once per main-camera batch, once for the HUD, etc. Its content describes
the view currently being drawn plus copies of main-camera data.

Packing: `float4` registers `cN` (byte offset = 16*N).

> **Live vs RenderDoc.** In the running game (ReShade add-on reading the
> mapped memory at Unmap) `c189` and `c192-c199` are **all zeros** in every
> Map: the game does not write them. RenderDoc keeps a persistent shadow copy
> of mapped buffers, so registers that are not rewritten show stale values
> from some earlier write. The disassembly confirms it: across all captured
> shaders, `cb1[196..199]` is read by **no** shader, and `cb1[189]`,
> `cb1[192..195]` by a single on-foot pixel shader. Only trust registers that
> shaders actually read (grep `analysis/*/shaders`): `c270-c275` (255 and 322
> shader files) and `c277-c279` are safe. Rows below marked *(stale)* must
> not be used.

| Register(s) | Content | Notes |
|---|---|---|
| `c189` | `(renderW, renderH, 1/renderW, 1/renderH)` *(stale)* | not written live; take the render size from the G-buffer depth target |
| `c192-c195` | "Reference" camera viewProj, camera-relative *(stale)* | constant for the whole frame. Equals the rendered viewProj when idle, differs by ~0.2 deg in flight, holds an unrelated matrix in the SRV: **do not use to identify the main camera** (section 5) |
| `c196-c199` | Main camera projection P *(stale)* | not written live, read by no shader; P is derived from `c270-c273` instead (see 1.2) |
| `c229-c232` | camera->world rotation (3x3 in xyz, `c232=(0,0,0,1)`) | |
| `c233-c236` | camera->world with camera position in `.w` | |
| `c237-c240` | screen-UV/depth -> view-space ray (inverse P in UV space) *(read by no captured shader)* | `c237=(2/sx,0,0,-1/sx)`, `c238=(0,-2/sy,0,1/sy)`, `c240.z=1/near` |
| `c241`, `c275`, `c276` | camera position (world, float3) | instance positions are made camera-relative with `pos - c275` |
| `c242`, `c274` | camera forward vector | |
| `c270-c273` | **viewProj of the view currently drawn**, camera-relative | the matrix actually used by the VS; shadow/other views put their own matrix here |
| `c277-c279` | world->view rotation (transpose of `c229-c231`) | used by PS for view-space normals |
| `c35-c38` / `c41-c44`, `c45-c48` | inverse viewProj / viewProj expressed in a second, differently oriented frame (sky / star-system orientation, has translation) | used by sky shaders (`cb2` of EID 8402 holds the same rotation); purpose not fully confirmed |
| `c297` | `(3072, 2048, 1/3072, 1/2048)` | sun shadow cascade tile size (6144x4096 atlas) |
| `c298-c331` | sun shadow cascade matrices/params | |

In the **main menu** (`Menu.rdc`) `c189-c199` are all zero; only `c270-c275`
are filled. Do not rely on `c192-c199` being present outside of the game world.

### 1.2 Conventions

Vertex shaders transform with (from the disassembly of every model VS):

```
p      = worldPos - cb1[275].xyz          // camera-relative position
clip   = p.x*cb1[270] + p.y*cb1[271] + p.z*cb1[272] + cb1[273]
```

i.e. **row-vector convention** (`clip = p * M`), registers are the rows of
`M` (HLSL `row_major float4x4` with `mul(p, M)`). The w column of `M`
(`c270.w, c271.w, c272.w`) is the camera forward vector.

The projection `c196-c199` is stored the other way round
(column-vector convention, `clip = P * v`, registers are rows of `P`):

```
c196 = ( sx, 0,  jx, 0    )      sx = 1.00088  (= sy / aspect)
c197 = ( 0,  sy, jy, 0    )      sy = 1.77935  (= 1/tan(vfov/2), vfov = 58.67 deg)
c198 = ( 0,  0,  0,  near )      near = 0.025 m
c199 = ( 0,  0,  1,  0    )      clip.w = +viewZ  (left-handed, +z forward)
```

* **Left-handed, +z forward, infinite far plane, reverse-Z**:
  `ndcDepth = near / viewZ` (1 at the near plane, -> 0 at infinity).
  Depth test is `GREATER_EQUAL` for opaque geometry.
* `viewZ = 0.025 / depth`. Depth buffer: `D32_FLOAT_S8X24_UINT`.
* **Vertical FOV** comes straight from the game option (`FOV` / `HumanoidFOV`);
  aspect = render aspect.
* `jx`, `jy` (`c196.z`, `c197.z`) are stored as **-0.0**, i.e. the engine
  already computes an off-centre term (probably for VR asymmetric frusta).
  This is where a projection jitter naturally goes.
* All camera matrices are **camera-relative** (no translation): the camera
  position is subtracted separately (`c275`). The "world" is a local
  reference frame (station, ship, planet surface), not galactic coordinates:
  coordinates stay within a few km.

### 1.3 Per-object constant buffer (non-instanced draws)

`cb0` (buffer `#3475`, 128-192 bytes declared) is a per-draw buffer used by
holograms, billboards, signage, particles and the HUD:

| Register(s) | Content |
|---|---|
| `cb0[4..7]` | **world*viewProj**, column-vector convention (`clip.x = dot(cb0[4], pos)`, ...) |
| `cb0[9..11]` | object->camera-relative-world 3x4 (`.w` = translation) |
| `cb0[0..3]` | misc scale/offset (atlas, UV) |

For main-camera draws `cb0[4..7]` = `P * V * W` with the same `P` (near 0.025).
For the HUD it is the HUD projection (near 0.1, far 999.9, also reverse-Z).

---

## 2. Per-object transforms (for motion vectors)

Two families of vertex shaders (see `analysis/*/shaders`, produced by
`tools/rd_disasm_all.py`):

### 2.1 Instanced models (ships, stations, characters, most geometry)

* Vertex input slot 0: `INSTANCEANDMODELDATAINDEX` (`R32G32_UINT`, per
  instance) -> index into a **structured buffer `t33`, stride 336 bytes**
  (one record per instance, ~2000-6500 records per frame).
* Vertex input slot 1: packed vertex data (`PACKEDVERTEXDATAA/B/C`, uint).
* Skinning/bones: structured buffer **`t38`, stride 48 bytes** (3x4 matrices),
  indexed from the record.

Instance record layout (offsets in bytes, confirmed by shader reads):

| Offset | Content |
|---|---|
| `+0`  | `uint` bone/sub-object base index (0 = rigid) |
| `+4`  | `float` uniform scale |
| `+8`  | packed rotation quaternion, 4 x 16-bit (`x*(1/32768)-1`) |
| `+16` | `float3` world position (local reference frame); `+28` `uint` flags |
| `+32..+79` | 16-bit index lists (bones/material) |
| `+288` | `float` (unknown) |
| `+292..+319` | second copy of position + scale + rotation, never read by any shader. **Not the previous frame**: equal to the current `+0..+31` in every record, also in consecutive frames with moving objects (section 5) |
| `+320` | `uint` passed to the PS by 3 shaders |

So per-instance world transform = `T(pos) * R(quat) * S(scale)` (+ bone matrix
for skinned/sub-objects). There is no matrix in a cbuffer for these draws.

### 2.2 Non-instanced draws

Use `cb0[4..7]` (WVP) and `cb0[9..11]` (world 3x4), see section 1.3. Particles and
sky use their own vertex formats / `cb2` (e.g. skybox EID 8402: `cb2[11..14]`).

### 2.3 Consequence for motion vectors

* **Camera motion**: reconstruct from depth with the main camera matrices of
  the current and previous frame (`c270-c273`/`c192-c195` + `c275`). Cheap and
  covers static geometry.
* **Object motion**: the game keeps no previous-frame transform, and the
  `t33` record order changes every frame. The add-on has to keep a copy of the
  previous frame's records and match them to the current ones (section 5),
  then run a velocity pass with the game's geometry and both transforms.

---

## 3. Frame structure and TAA injection point

Same structure in all in-game captures (Coriolis EIDs):

| EID | Pass | Targets |
|---|---|---|
| 47-176 | compute (culling, setup) | |
| 201-1168 | spot/point light shadows (perspective) | `R16` depth 512x512 |
| 1210-3625 | sun shadow cascades (ortho, 5 views) | `R16` depth 6144x4096 atlas |
| 3717-7812 | **G-buffer** (opaque) | RT0 `R10G10B10A2` (normals), RT1 `RGBA8` (albedo), RT2 `RGBA8` (material), RT3 `R11G11B10F` (emissive -> becomes the HDR scene), DS `D32S8` - all 3840x2160 |
| 7813 | copy of RT0 normals | |
| 7834-7847 | linear depth `R32F` + compute (depth pyramid) | |
| 7876-8014 | decals into G-buffer (depth test, no write) | |
| 8030-8148 | compute: AO, light culling | |
| 8172-8265 | deferred lights (volumes + indirect dispatch) | **HDR `R11G11B10F` #3917** + `R16` |
| 8289-8356 | half-res (1920x1080) volumetrics/fog, upsample to `RGBA16F` | |
| 8402-8446 | sky box, star field (7370 instanced quads) | HDR + depth |
| 8471-8528 | sun-occlusion view (other camera, 960x540) + compute | |
| 8552-8847 | planets, atmospheres, sun | HDR + depth |
| 8866 | fullscreen fog/volumetric composite | HDR + `R16` |
| 8890-10307 | **forward transparents** (particles, glass, holograms, lights) | HDR + depth |
| 10332-10393 | small 1024x1024 offscreen pass + compute + 4 draws into HDR (flare/glow, unidentified) | |
| 10394 | **copy HDR -> #3920** (scene copy for refraction) | |
| 10416-10458 | luminance/exposure downsample | 960x540, 320x180 |
| 10482-10598 | post-copy transparents (beams, shields, dust particles) | HDR + depth |
| **10618** | **bloom starts** (reads HDR) | 1920x1080 ... 120x67 |
| 10756-10806 | glare/DOF (480x270) + compute | |
| 10827 | **tonemap** -> LDR `RGBA8` 3840x2160 | |
| 10848-10885 | **SMAA** (edges `R8G8`, weights `RGBA8`, blend) | 3840x2160 |
| 10899 | **SSAA downsample** 3840x2160 -> 2560x1440 backbuffer | |
| 10927-10961 | HUD/UI overlay, own depth `D32S8` 2560x1440 | backbuffer |
| 10966 | Present | |

**TAA injection point**: after the last draw into the HDR scene target
(EID 10598 here) and **before the first bloom downsample** (EID 10618).
Detection that does not depend on EIDs: the first draw whose render target is
a half-size `R11G11B10_FLOAT` and that samples the 3840x2160 `R11G11B10_FLOAT`
scene texture (bloom downsample PS `b196cbbdf516e150` in this build; tonemap PS `380822531cf1f3d4`, SSAA downsample PS `2192bc2cb917f8bb`, main model VS `63d33a9c14411ed8` - all 3DMigoto hashes). At that point:

* scene color: `R11G11B10_FLOAT`, render size (no alpha; TAA history should
  be `R16G16B16A16_FLOAT`);
* depth: `D32_FLOAT_S8X24_UINT` (typeless `R32G8X24`), reverse-Z, includes
  transparents that write depth (particles mostly do not);
* SMAA runs later on the LDR image; with TAA it should be disabled (`AAMode`)
  or left as a light edge pass.

**Resolve point before the HUD (live frame trace)**: cockpit holograms do
not write depth, so camera-based motion vectors give them the motion of
what is behind them and they ghost under TAA. A one-frame trace of the live
game (EDAA "Dump/trace", 2560x1440, no supersampling, in flight) shows a
different order than the September RenderDoc captures: the fog composite
(live pixel shader `e569985b041c66db`, binds the scene depth too) comes
*before* sky, stars and planets, so it is not a good split point. The
cockpit HUD/holograms (pixel shader `b4523c39a461fd35`, depth test on, no
depth write, blending; the shader the ED Screenshot 3DMigoto fork hides)
are all in the last group of draws into the HDR scene, which starts right
after the exposure downsample of the HDR scene (`R11G11B10_FLOAT` at 1/4
render size, e.g. 640x360) and ends at the bloom. The add-on resolves at the
first draw into the HDR scene after that downsample (or at the first HUD
shader draw): the HUD is composited after the TAA, not jittered, not
accumulated. Note that D3D11 render target binds always report 8 slots
(empty ones included); count the non-empty ones.

**Law & Disorder update (2026-12-09): resolve point after the scene copy.**
Five captures (`Captures/2026-12-09-frame2157/4853/17025/27168/38217`,
2560x1440, cockpit, on foot, stars in view). `cb1` is one register shorter
from somewhere above `c92` (camera block: section 1), so every shader that
reads those registers changed hash although its code did not:

| Shader | Before | Now |
|---|---|---|
| cockpit HUD/holograms PS (same code, cb1 indices -1) | `b4523c39a461fd35` | `3e934d97cbcd7307` (VS `e625acc760d9a8a1`) |
| lens flare VS (same code, texel size now `c331`) | `67f61c49b735ca4e` | `38202a28e2b7049d` |
| main model VS (t33 stride still 336, same reads) | `63d33a9c14411ed8` | `7b407b5971ac4544` |
| other HUD-group PS (old ship_inside -> 27168) | `4a533b975e4998bf`, `c4f04894e3f6ae79`, `9798f7cba8194a6c` | `d1acf9cb9a382c30`, `c99fe0e26fb7d976`, `b8091a679addbe1b` |

Unchanged: bloom downsample `b196cbbdf516e150`, lens flare PS
`30d735119c892bde`, linear depth PS `6dbaa95de389a537`, sun shadow PS
`77cb0c225019d08b`, tiled lighting `932e687ab8739aeb`/`a6542bbe3011f87f`,
AO `403797e056b7801d`, tonemap `380822531cf1f3d4`, SSAA downsample
`2192bc2cb917f8bb`. Not seen in these captures (not re-checked): tiled
lighting `b499f7667d34932c`/`083dc2646abe2d51`, system map PS (two of the
three read `cb1[295]`, so they probably changed hash too).

The frame order changed in one place: the exposure downsample right after
the scene copy (`R11G11B10` 1/4 size, 960x540 + 320x180 at 4K) is gone. The
remaining luminance pass is after bloom (320x180, PS `c98ff62818d16931`).
Order now: ... world transparents -> **copy HDR -> same-size `R11G11B10`
(CopySubresourceRegion, the refraction source)** -> last group of draws into
the HDR scene (cockpit HUD/holograms, the lens flare in the middle of them,
a few post-copy world draws) -> bloom. Since the HUD hash and the exposure
marker were both lost, the add-on fell back to "before bloom": the HUD was
jittered and accumulated (ghosting/flicker), and the lens flare lost its
stable depth (flicker of star ghosts back).

The scene copy is in every capture, old and new (30 dumps in `analysis/`:
cockpit, station, planet, SRV, on foot, free camera, menu, loading, maps),
exactly once per frame and always before bloom; in the old captures it was
directly before the exposure downsample, so "first draw after the scene copy"
is the same split point as before. The add-on now resolves there (copy
events `copy_resource` / `copy_texture_region` with the HDR scene as
source); the HUD shader and the exposure downsample stay as fallbacks, then
the bloom downsample. Note: at 2560 the second bloom mip (640x360
`R11G11B10`) has the old exposure size, so the exposure marker now fires
inside bloom (harmless: the resolve has happened by then).

**Law & Disorder, second set** (`Captures/2026-12-09 204254`: galaxy and
system map at 1x, then ship, on foot, galaxy and system map at 0.5x,
render 1280x720 for a 2560x1440 display):

* System map PS: bodies `f5938f31368af521` -> `360eb4701dbc483e` (same
  code, cb1 -1), `723db111682fbc7b` unchanged (reads only `cb1[91]`),
  `d7e5ff175bc127a8` not drawn (already absent in `sysmap2`). Both are in
  the map frames only (checked against all 11 new dumps).
* Galaxy map: 2 G-buffer draws, no sun shadow pass: still caught by the
  "no shadows, < 32 G-buffer draws" rule (no shader hash needed).
* 0.5x: same order as 1x at render size (scene copy, HUD group, lens flare,
  bloom from 640x360, luminance 160x90, tonemap 1280x720), then one
  fullscreen triangle (now 3 vertices, was a 4-vertex quad) with
  `2192bc2cb917f8bb` reading the tonemapped image in PS `t0` into the
  back buffer: the upscale draw EDAA replaces, recognised as before.
* On foot, a fullscreen triangle is drawn right after the scene copy
  (`cfd7b42fc6b1d609`, VS `3b9a34a2baba33d8`, depth GREATER_EQUAL, dual
  source blend `dst * o1 + o0`): the helmet visor. It re-samples the scene
  copy (`t1`) with a distortion and tints the scene; 55 % of the texels
  change. The lens flare (additive, `SrcAlpha, One`) changes 90 % of the
  texels when a star is in view.
* HUD mask (upscaling): pixels changed between the resolve point and bloom.
  Simulated with the `ps_hud_mask` rule (before its 3x3 dilation): ship
  13 % (HUD and holograms; the flare falls inside it), on foot 12 %, of
  which 6.6 % from the visor and 4 % from the flare. Mask pixels are
  upscaled as unjittered content (TAAU) or current-frame only (DLSS,
  XeSS), so the jittered world under the visor/flare shook. The visor pass
  was meant to be excluded, but the mask was updated after it instead of
  before. Now both fullscreen passes and the lens flare are kept out of the
  mask: mask updated right before them, snapshot taken again right after.

**Resolution handling**: everything up to SMAA runs at
`display x SSAAMultiplier` (`cb1 c189`); a single fullscreen draw downsamples
to the backbuffer before the HUD. Bloom/glare work at fixed fractions of the
render size. For DLSS/XeSS later: render size = `SSAAMultiplier` < 1, but note
that post-processing (bloom, tonemap, SMAA) runs at render size *before* the
game's own upscale, so an upscaler injected at the TAA point would have to
output render-size x factor and the post chain would have to follow (needs
resizing the post targets or upscaling later, after tonemap).

---

## 4. Things that complicate jitter

1. **Shared camera cbuffer, many Maps per frame**. Shadow views, the sun
   occlusion view, the HUD and the main camera all go through `cb1`.
   Only the main camera may be jittered. Nothing in `cb1` itself says
   "main camera": `c192-c199` is not written live (see the note in 1.1), so
   any test using it fails in game. What the add-on does instead:
   * a perspective camera update is `c273 = (0,0,near,0)` with `c270-c272`
     = rotation * projection (w column of unit length; the x/y column
     lengths give sx, sy, hence FOV and aspect; `c273.z` is the near plane);
   * the **scene depth** is the largest depth buffer bound together with 4
     render targets (G-buffer pass; the 256x256 probe also binds 4); its size
     is the render size;
   * the **main camera** is the perspective camera bound (last written to
     `cb1`) during the most draws into the scene depth in the frame.
   This also covers the **first-person body/weapon on foot**, drawn into the
   same G-buffer with near 0.0675 and a narrower FOV (fewer draws, so not the
   main camera, but still jittered since it targets the scene). The sun
   occlusion view (same projection) renders elsewhere and is not counted.
   (`tools/check_layout.py` still classifies captures with `c196-c199`,
   which is only valid in RenderDoc.)
2. **Two matrix sources**. Instanced models use `cb1 c270-c273`; holograms,
   billboards, particles and decals use the per-draw `cb0[4..7]` (WVP); the sky
   uses `cb2`. Patching matrices means patching all of them.
   Alternative: **jitter through the viewport** (`RSSetViewports` with a
   sub-pixel `TopLeftX/Y`) for draws into the scene targets. It is
   matrix-agnostic and equals a projection jitter for rasterisation.
   Fullscreen/screen-space passes into the same targets (lighting, fog
   composite, 8014, 8866) must not be shifted: restrict to draws with depth
   test enabled, or exclude 3-vertex draws.
3. **Inverse matrices** derived from P (`c237-c240`, `c35-c38`, compute
   `cb1 c8-c11` of the light dispatch) are used by deferred lighting to
   rebuild positions. If P is jittered they should get the same offset;
   with viewport jitter they are off by < 0.5 px, which only matters for SSR
   and contact shadows.
4. **The reference frame depends on the situation**. In `Ship inside.rdc`
   (docked) the camera forward is exactly `(0,0,-1)` at `(0.5, 0, -59.4)`:
   the scene is rendered in ship-local coordinates. In flight
   (`Cockpit turn`) and in the SRV, the frame is a local world frame
   (asteroid field, planet surface): the camera moves and rotates, static
   objects keep their position, and the ship/SRV and its cockpit move through
   their instance transforms (section 5). Either way some pixels are wrong
   with camera-only motion vectors: the exterior when docked, the cockpit in
   flight. Per-object motion (section 2.3) is required.
5. **Cockpit UI is diegetic**: the holographic panels are drawn in the main
   HDR pass with the main camera, so they would be jittered and accumulated.
   They are static in the ship frame, so they will reproject well, but thin
   text will lose some sharpness. The 2D HUD overlay (backbuffer, after the
   downsample) is not affected.
6. **Other views rendered in the same frame** (never jitter):
   spot/point shadows (512^2), sun cascades (6144x4096), sun occlusion (960x540),
   1024^2 offscreen pass, ship hologram target views (512^2, near 0.01,
   `Ship inside.rdc` EID 16339/16361), and a **complete 256x256 deferred
   scene** (environment/reflection probe, `Light distord.rdc` EID 16564-24076)
   whose draws are interleaved with the main pass. Filtering by render-target
   size handles all of them.
7. **Half-res volumetrics** (1920x1080, `RGBA16F`) are reconstructed with the
   full-res depth; jitter will make them shimmer slightly unless they are
   accumulated by TAA after the composite (they are, since the composite is
   before the injection point).
8. **Terrain checkerboard rendering** (`TerrainCheckerboardRenderingEnabled`,
   on in `Settings.xml`, off in `Custom.4.4.fxcfg`) is itself a temporal
   technique. Its interaction with jitter is unverified; test with it off.
9. **VR**: not captured (`StereoscopicMode=0`). Two eyes would mean two main
   views per frame with off-centre P (`c196.z/c197.z`), both need jitter and
   separate histories.
10. **No cubemaps** were seen in the main path apart from the 256^2 probe scene.
11. **EDHM** (3DMigoto) replaces 17 of the shaders used in this frame, including G-buffer PS/VS (e.g. VS `d3e3a357a39baea5`), particles, a bloom PS and the **tonemap PS `380822531cf1f3d4`**. None of them changes the camera constants, and the TAA point sits before the tonemap, so EDHM and TAA should coexist; EDHM was not loaded when the RenderDoc captures were made.
12. `libxess_dx11.dll` (XeSS SDK 2.0.2) sits in the game folder but the game
    executable does not reference it (only FSR1/CAS upscaling strings exist);
    it is not used by the game.

---

## 5. Consecutive frames: motion

Captures `Cockpit turn-frame6427/6428` (flying through an asteroid field
while turning) and `SRV-frame25785/25786` (driving), each two consecutive
frames saved as two files. Settings differ from the first set: display
1440x900, render size **2160x1350**, FOV 64.55 / 63.97 deg, aspect 1.6.
Resource ids are the same in both files of a pair (same process), e.g. the
`t33` buffer is `#56917` in all four. Tools: `tools/compare_instances.py`,
`tools/rd_buffer_dump.py`, `tools/check_layout.py`.

**Camera**

| | Cockpit turn | SRV |
|---|---|---|
| camera position `c275` | `(1278.5, 2694.3, -1856.3)` -> `(1285.0, 2698.7, -1858.5)`, 8.08 m/frame | `(-56.27, -102.92, 1.86)` -> `(-56.90, -103.08, 1.43)`, 0.77 m/frame |
| forward (w column of `c270-c272`) | `(0.8116, 0.5188, -0.2687)` -> `(0.8152, 0.5149, -0.2651)` | rotates too |
| `c192-c195` vs `c270-c273` | ~0.2 deg apart (head look / camera shake) | unrelated matrix (non-zero z column) |
| zoom of `c270` vs `c197` | 1.000 | 0.998 |

The camera itself moves in these frames: the reference frame is a local
world frame, not the ship (compare with `Ship inside.rdc`, section 4.4).

**Instance buffer `t33`**

* `+292..+319` equals the current `+0..+31` in all 7241 (cockpit) and
  1163 (SRV) records of the second frame, including those that moved:
  **it is not a previous-frame transform**.
* **Record order is not stable**: no record of the cockpit pair is at the
  same index in both frames (the same objects shift by ~119 slots). In the
  SRV pair most low indices are stable. Matching has to be by content.
* Static world objects keep exactly the same position: 7049/7241 cockpit
  records and 1046/1163 SRV records have a bit-identical position in the
  previous frame. Asteroids still change rotation every frame (they spin):
  7028 of those have a different quaternion.
* The ship's own instances (cockpit, within 60 m of the camera: 89 records)
  move by about the camera displacement, `(6.2, 4.5, -2.4)` m vs
  `(6.4, 4.3, -2.3)` for the camera, slightly different per part because
  the ship also rotates; their quaternion changes. Same for the SRV parts
  (~0.55-0.7 m/frame).
* `+288` changes every frame for most records (meaning unknown).

**Consequences for motion vectors**

1. Camera reprojection (depth + current/previous `c270-c273` and `c275`)
   is correct for static world geometry, which is most of the screen in
   flight and in the SRV. Asteroid spin is a small extra error.
2. The cockpit / SRV body is attached to the camera and moves with it. With
   camera-only vectors it would get large wrong motion (8 m/frame at 3 m
   distance), so it needs object motion. It is also the most visible part.
3. There is no previous transform in the game data: the add-on must keep
   last frame's `t33` (or the per-draw `cb0`) and find each instance's
   previous transform. Candidates: match by mesh (draw call: index buffer +
   first index + vertex buffer) and nearest previous position; for the
   ship body, a single rigid "ship delta" (previous -> current) applied to
   all instances close to the camera would cover the cockpit.
4. A cheap first version: camera reprojection everywhere plus a rejection
   test in the TAA resolve (neighbourhood clamp), and a mask for pixels
   whose depth is within a few metres of the camera (cockpit / SRV) that are
   reprojected with "zero screen motion relative to the camera" when the
   camera is attached to the vehicle. Good enough to start, refined later
   with real per-object vectors.

## 6. Open questions

* How to tell in the add-on which situation applies (ship-local frame when
  docked vs world frame in flight): candidate is whether the camera
  position `c275` changes from frame to frame.
* Exact meaning of `c35-c48` (second frame), `c191`, `+288`, and of the
  1024^2 offscreen pass.

## 7. Stencil: the player's vehicle

The scene depth-stencil buffer (`D32_FLOAT_S8X24_UINT`) carries per-pixel
flags. Bit `0x80` is set exactly on the player's own vehicle: cockpit in
flight (0x90/0x94/0x95), SRV interior, cockpit when docked (0xB0/0xB4/0xB5);
it is absent on foot and in external/free cameras. Other values seen: 0x05,
0x15, 0x20-0x25, 0x30/0x34 (world). Read with `tools/rd_stencil.py`; used by
the add-on as the "attached to the camera" mask
([motion-vectors.md](motion-vectors.md)).

## 8. System map

`sysmap.rdc` (1920x1080, no supersampling): the system map is rendered
through the same G-buffer and HDR path as the game world (4 G-buffer draws,
57 draws into the HDR target: bodies, orbits, rings, icons), then exposure,
bloom, tonemap and the 2D UI. There is no exposure-to-scene "HUD pass", so
the HUD resolve point is not found and the TAA would run at the bloom point,
over the whole map.

Signatures, checked against all 12 captures:

* 15 pixel shaders appear only in the map frame; drawn on every map frame:
  `d7e5ff175bc127a8` (18 draws), `f5938f31368af521` (18),
  `723db111682fbc7b` (3);
* no sun shadow cascade pass: 0 orthographic camera updates in `cb1`, against
  5-6 in every in-game frame (cockpit, station, SRV, on foot, free camera).
  The main menu and the loading screen have none either.

* almost no G-buffer geometry: 4 G-buffer draws in the map, against 476 in
  the main menu hangar (which has no sun shadows either) and 119 to 2873 in
  game. "No sun shadows and fewer than 32 G-buffer draws" separates the map
  from the menu; the loading screen (5 draws) also matches.

`sysmap.rdc` again (2560x1440, October 2026), pass by pass:

* the 2D map UI (panels, text) is drawn first into its own R8G8B8A8 target
  (76 draws with a D24S8 depth) and composited after the tonemap;
* G-buffer (10 draws, GREATER_EQUAL), lighting, then 57 draws into the HDR
  target: bodies (`f5938f31368af521`, depth write), orbits
  (`585da4349c0b97d9`, `b161b02137d7d2e2`, depth test without write), body
  icons and markers (6-index quads, no depth test);
* exposure downsample (640x360 = 1/4), bloom, tonemap into an R8G8B8A8
  target, one draw into the back buffer (it only reads the tonemapped image),
  then the 2D UI;
* one perspective camera in cb1 for the whole scene (c270-c275, near 0.025,
  no off-centre terms), so camera motion vectors work as in game. Orbits do
  not write depth: their motion comes from what is behind them (sky =
  rotation only), which is wrong when the camera translates.

Resolve after the exposure downsample, before bloom, the 2D UI untouched.
First test: trails on everything while panning. The stencil plane carries the
"player's vehicle" bit on the map too, so the vehicle mask zeroed the motion:
it is disabled on the map. Then the EDAA TAA and XeSS are clean, DLAA still
smears: in the motion vector view the bodies get one uniform motion and the
background none while the bodies move along arcs, so part of the panning is
not in c270-c275 (objects moved rather than the camera). The TAA and XeSS
clip such history, DLSS trusts the vectors. An exception only for DLSS was judged
too hacky: the system map stays without anti-aliasing (paused, as before).

`galmap.rdc` (galaxy map): a G-buffer bind with fullscreen draws only, then
about 430 draws into the HDR target, all without depth test: instanced star
points (52472 and 15291 instances), nebulae, about 400 route and icon quads.
The depth buffer stays empty, so no camera motion vector can be rebuilt for
the stars, and no scene draw counts for the main camera ("waiting for two
frames with a main camera"). It is left without anti-aliasing (and, since
v0.3.2, without jitter).

## 9. High-resolution screenshot (Alt+F10)

Captures `highres-frame21611/21612/21613` (three consecutive frames while
the game saves an Alt+F10 screenshot). The game renders the big image as
tiles, one per frame, through the normal pipeline at the normal render size
(2560x1440 G-buffer). Only the camera changes: the main viewProj
(`c270-c273`) becomes a zoomed, **off-centre** projection.

With `f` = the w column (forward), the off-centre terms are the x and y
columns projected on `f` (`dot(col_x, f)`, `dot(col_y, f)`); the remaining
lengths are the zoomed scales:

| Frame | off-centre x, y | sx, sy (normal: 1.0, 1.78) |
|---|---|---|
| 21611 | 2, 1 | 4.0, 7.1 |
| 21612 | 0, 1 | 4.0, 7.1 |
| 21613 | 0, 1 | 4.0, 7.1 |

The same terms are 0 for every view with a near plane >= 2 cm in all the
other captures (the game has no projection jitter); only small offscreen
views with near 0.01 (probes, target hologram) are off-centre in normal
frames. The add-on uses this to pause jitter and TAA from the first tile
on (`camera_tracker.cpp`, see addon.md); otherwise the history blends the
tiles together and the jitter shifts them. Tool: off-centre terms are easy
to list from a `rd_dump_frame.py` dump (`check_layout.py` prints the views).

## 10. Lens flare (star ghosts) and its occlusion test

Found on the ED Ray captures (Documents\ED Ray captures, e.g.
20261117-173207, 2560x1440, EDAA jitter active). Shaders decompiled with
vkd3d-compiler (DXBC -> SPIR-V) + spirv-cross.

The lens flare is one instanced draw, present in every capture (two when
two light sources are in view), and always the **last draw into the HDR
scene, right before the first bloom downsample** (`b196cbbdf516e150`):

* VS `67f61c49b735ca4e` (`38202a28e2b7049d` since Law & Disorder: same
  code, cb1 one register lower), PS `30d735119c892bde`, 6 indices x 12 instances
  (one sprite per ghost), additive blend, no depth test, viewport not
  jittered (it is drawn after the EDAA resolve);
* PS: two BC7 2048x1024 sprite atlases, colour x `cb1 c92`, `c90`;
* VS `t0`: the game's linear depth (`R32_FLOAT`, render size, built from
  the jittered G-buffer depth), sampler `s0` point filter, clamp.

Occlusion test, all in the VS: the light is projected with the cb0
matrix rows 4, 5, 7 (not jittered: EDAA jitters with the viewport), then
**25 point taps on a 5x5 grid, one texel apart** (`1 / cb1 c332.xy`),
centred on the light. Each tap is 1 when the light's depth is closer than
the scene depth. Visibility = count x 0.04; it multiplies the ghost colour,
and the sprite is culled (position 0) when no tap is visible. The ghost
size is already attenuated towards the screen edges by the game
(`1 - |ndc| x (1 - v3.zw)`, clamped to [0.2, 1]).

Consequences with jitter:

* the depth buffer moves by up to +-0.5 texel each frame while the taps do
  not: when an occluder edge (canopy frame, strut, station edge) lies in
  the 5x5 window, whole tap columns/rows flip, i.e. 4 % per tap, 20 % per
  column, every frame;
* near or past the screen edge the clamp sampler sends many taps to the
  same border texels, so one texel decides up to 5 taps: bigger jumps,
  this is the "flicker when the star is at the screen edge";
* the draw comes after the TAA resolve, so nothing smooths it. Moving the
  resolve after it would not help either: the ghosts are smooth sprites,
  the neighbourhood clip box is tight, the per-frame change goes through.

Without jitter the test is stable (same texels every frame), which is why
the game alone does not flicker. The game's bloom first downsample is
already a Karis average (13 taps, weights 1 / (1 + luma)), and the TAA
filters in compressed HDR, so a Karis average is not the missing piece.

Fix (option "Stable lens flare", addon.md Known limits): this draw gets a
depth that does not move with the jitter, accumulated by EDAA after the
motion pass (`flare_depth.hlsl`) and bound to VS `t0` for this draw only,
so the game's test stays as it is. The game's linear depth is
`cb2.z / (z + cb2.w)` with cb2 = (near, -0, near, -0), clamped to 1e17
(pixel shader `6dbaa95de389a537`); the stable depth uses the same form.
