# Native renderer survey (stage 1)

How Kung Fu Panda talks to the GPU, and what a D3D-level native renderer would replace.
Addresses are in the decrypted executable image (base 0x82000000). This file lists addresses only,
no game code.

## The Direct3D library

The game links the Xbox 360 Direct3D library statically. It is one contiguous block:

| | |
|---|---|
| Range | 0x821F0000 – 0x82212000 |
| Functions | 562 (about 35,000 instructions) |
| Called from game code | 181 entry points, by 273 game functions, at 684 call sites |
| Small setters (40 instructions or fewer) | 112 of the 181 |
| Device pointer | global at 0x8200114C |
| Ring buffer reserve | 0x822036E8 |

Only 48 functions in the whole executable write GPU command packets, and all but a few unused
ones are inside this block. So the game never builds GPU commands itself: everything goes
through the library, and the library is the right place to cut over.

## Draws

Every draw goes through five functions, called from about 12 places in the game:

| Function | Packet | Game call sites |
|---|---|---|
| 0x82201620 | indexed draw, 4 dwords | 5 |
| 0x82201238 | non-indexed draw | 2 |
| 0x82200780 | non-indexed draw (inline variant) | 3 |
| 0x82201A78 | draw, other variant | 1 |
| 0x82201EF0 | indexed draw, other variant | 1 |

Each one flushes dirty state through 0x8220A340, then writes the draw packet with the predicate
bit set (`0x2201`).

## State

The library keeps a full copy of the GPU registers inside the device object, with 64-bit dirty
flags at device+16. Setters only write that copy and set a dirty bit; the flush at draw time
writes the dirty groups to the ring. The most-used entry points:

| Function | Game callers | What it does |
|---|---|---|
| 0x821F45F0 | 53 | set vertex shader (device+12692) |
| 0x821F4998 | 49 | set pixel shader (device+12696) |
| 0x821F4160 | 45 | set float shader constants (vector copy into the device) |
| 0x821FCC90 | 29 | release a resource (reference count) |
| 0x821F0E30 | 25 | render state setter |
| 0x821FC4E0 | 16 | set texture (writes a fetch constant) |
| 0x821FF868 | 10 | resolve (render target to texture copy) |

Seven game functions call 10 or more different entry points. Those are the game's own
renderer core (0x824EB8F0, 0x823C6770, 0x825F4A50, 0x823C58D0, 0x824ED960, 0x828CCF78,
0x823E0408), so the game already funnels its drawing through a small material/mesh layer.

## Render targets

From the pass log at the opening area: the main pass is 1280x720 without MSAA, plus a
1024² shadow map, a 384² 4x water reflection, bloom and a few small EDRAM tricks. All of them
fit in the 10 MB EDRAM, so no predicated tiling was seen there. Every pass ends in a resolve,
which the emulator does as a compute copy out of its EDRAM buffer.

## What this means

A native renderer does not need to replace 181 functions. It needs:

1. **Draw hooks** at the five draw functions. At each draw, read the device's register copy
   (shaders, constants, fetch constants, render state) directly and record a Vulkan draw.
   The PM4 ring, packet parsing and the command processor drop out.
2. **Render targets as real Vulkan images**, keyed by the D3D surface set with
   SetRenderTarget, instead of the emulated EDRAM. Resolves (0x821FF868) become either nothing
   (the image is sampled directly) or a plain copy. This removes the EDRAM load/store and the
   compute copies, and keeps each pass in one render pass, which is how Adreno wants it.
3. **Shaders** from the existing translator, cached by hash as today.
4. **The same textures and vertex data** in guest memory, already shared with the GPU.

The emulated path stays as the fallback (one switch), so each step can be compared with it.

## Stage 2: the device state map

The flush at draw time (0x8220A340) and the dirty-group writer (0x82208E70) show how state
reaches the GPU:

- The device's register copy is **not a flat register file**. It is packed in groups (for
  example the register at 0x2001 lives at device+10372 and 0x2208 at device+10580), and most
  render state is uploaded in bulk with SET_CONSTANT packets (`0x2D01`) straight from those
  groups. Only 29 registers are ever written one at a time, mostly by the draw, clear and
  resolve functions.
- Shaders are bound at flush time from device+12692 (vertex) and device+12696 (pixel); their
  microcode is loaded with IM_LOAD packets, constants with LOAD_ALU_CONST.

So reading the device object directly would mean decoding every group layout by hand, and
getting any of them wrong breaks rendering in ways that are hard to see. The packet stream
already carries exactly the same values, and the SDK decodes it into a register file on its
own CPU thread. Our measurements show the CPU side is not the limit (the game reached 52-60 fps
with GPU work skipped, packet decoding included).

**Revised plan:** keep the packet stream as the state source and replace the **GPU back end**
under it, which is where the cost is:

| Cost today | Native back end |
|---|---|
| Render targets live in an emulated 10 MB EDRAM buffer; every pass loads and stores it | Each render target is a real Vulkan image, kept for as long as its pass lasts |
| Resolves are compute copies out of EDRAM, then texture re-uploads | The image is handed to the texture that the resolve writes (hook at 0x821FF868 gives source surface and destination texture); a plain copy only when formats differ |
| Render passes break at every resolve and state change | One render pass per D3D pass, stored on chip (Adreno tiles) |
| Per-draw descriptor and constant updates | Descriptors cached per texture set, constants in one ring buffer per frame |

The D3D hooks are used only for what the packet stream does not say: which surface a resolve
turns into which texture, and where passes begin and end.

## Stage 3: where the back end plugs in

How the SDK's Vulkan back end handles render targets today (host render targets; Adreno has no
fragment shader interlock, so the storage-buffer EDRAM path is never used):

- Render targets are real images already, keyed by EDRAM base, pitch, format and MSAA, but each
  is allocated at the **full EDRAM height** for its pitch (up to 2048 lines), and every render
  pass loads and stores the **whole image** (`renderArea` = full framebuffer).
- When the same EDRAM range moves to a different target, the SDK copies it with generated
  transfer shaders (about 2,800 lines of code).
- Every resolve goes render target -> EDRAM storage buffer (compute) -> guest memory (compute),
  then the texture cache sees the pages change and reloads and untiles the texture (compute)
  on its next use. `TryDirectResolve` exists but is a stub that always falls back.
- At least 13 things end a render pass: any pending barrier, texture loads, buffer uploads,
  resolves, transfers, queries, framebuffer changes, submissions. On a tiled GPU each break
  writes the whole image out and reads it back in.

**Decision: plug in beside, not replace.** The new back end becomes a third render-target path,
`gpu.vulkan.render_target_path = "native"`, next to the existing one, so any scene can be
compared by changing one setting. It is built in steps, each measured on the Thor:

| Step | Change | Expected saving at the spot |
|---|---|---|
| 3a | Clip each render pass and image to the area actually drawn (720 lines, not 2048; 384 for the reflection) | Load/store traffic per pass break drops by 2-5x |
| 3b | Direct resolve: copy the render target image straight into the texture's image, and tell the texture cache the range is already loaded, so no EDRAM dump, no guest-memory write, no reload | The three compute passes per resolve, plus their pass breaks |
| 3c | Hoist texture loads and buffer uploads in front of the render pass, batch barriers | Most mid-pass breaks |
| 3d | Load only what a pass reads, store only what is read later (don't-care for depth after its last use, clear instead of load) | Bandwidth on Adreno's tiles |
| 3e | Cache texture descriptor sets per texture set | Per-draw CPU and descriptor writes |

Guest memory is still written lazily when something on the CPU side reads a resolved range
(rare, but some effects read back), so behaviour matches the existing path.

## Estimate

| Stage | Work |
|---|---|
| 2. Device state map | name the device fields the flush writes; compare against the register log |
| 3. Draw path for menus | hooks, state translation, render targets, resolves as copies |
| 4. Opening area | MSAA reflection, shadow map, bloom chain, EDRAM tricks |
| 5. Adreno tuning | render pass merging, descriptor caching, scaling and FSR |
| 6. All levels | test and fix |

Stages 2 and 3 are the riskiest; once menus draw natively, the rest is mostly cases.

## Stage 4: native scene renderer (plan)

### Why (measured 2026-12-16 at the opening spot, Turnip T31v2)

- The game's ~2,230 draws a frame cost about 4 µs each on the Thor; the same number of draws
  with small native shaders cost about 0.45 µs each.
- The difference is constants: before every draw the driver copies each bound constant block
  into the GPU's constant memory. A 4 KB block indexed at run time, rebound per draw, costs
  ~2.5 µs a draw (with copying off, +1 ms instead of +5–6 ms for 2,200 draws). The translated
  Xenos shaders are exactly that shape. Multi-draw indirect and the driver preamble do not help.
- So a renderer with its own shaders and tiny per-draw data (push constants, per-frame data bound
  once) removes most of the ~8 ms of per-draw overhead, plus some vertex and pixel work.

### What the game draws with

- The renderer is Treyarch/Luxoflux's **NGL**: a list of `nglRenderNode` objects, each with a
  render virtual (vtable slot 2). Scene meshes are `nglFXShaderNode` (render 0x826F54E8) with an
  `nglFXShader` (vtable 0x820C5C58); morph meshes are `nglMorphGeometryShaderNode` (render
  0x828380E0); particles are the `aps*` nodes (billboards, quads, simple meshes); text is
  `nglStringNode` (0x828CCF78) and `nglQuadNode` (0x828CD620).
- Materials are one family: `global.str` holds about 1,375 precompiled vs_3_0/ps_3_0 shader
  permutations with constant tables, all built from the same named parameters: Diffuse_Texture1–4
  with MatX/MatY/MatZ/MatT transforms, Diffuse_Color, Texture_Opacity, Normal_Map (+ HeightScale,
  opacity options), Specular_Map / Color / Power, ReflectionMap, Glow, Edge_Color/Power, fresnel,
  BoneArrayWorld (skinning), LuxLightSet_{Ambient, Irradiance, Dir_*, Pos_*}, LuxFog_*,
  LuxShadowMap_* / luxShadowMapMat, projected textures. A native **uber-shader with feature
  flags** read from each permutation's parameter list can cover them.
- Levels (`levels/*/level.str`) are one zlib stream ('strm' header); models are `.lux`.
  The native renderer does not parse them: it reads meshes, textures and parameters from the
  game's own objects in memory at draw time, after the game has loaded them.

### N0 survey results (opening spot, per frame)

- The node render functions above draw almost nothing at the spot: ~6 particle quad nodes,
  `nglFXShaderNode`'s render was never called. The scene goes through a render-item path:
  - 0x827F7938 (a virtual, render item) calls 0x82857890 once per material pass until it
    returns 0 (~2,500 calls, ~1,300 draws). Its arguments: r4 the mesh block, r6 the pass list
    (count at +12, 228-byte pass records at +16), r8 the pass index.
  - 0x8219FCC8 (reached through a function pointer at 0x820BD780 / 0x820CDE50) draws batched
    geometry from a shared index buffer: ~520–675 draws.
  - Both call **0x827ECE60** (material setup from a 228-byte pass record in r4), then one
    indexed draw, then 0x827EBF40 (undo). That pair is the native renderer's cut point.
- The mesh block drawn by 0x82867E30: vertex buffer object at +44, stream description at +132
  (stride at [0]), vertex bytes at +76, index buffer object at +88, index bytes at +120,
  indexed flag at +124, index size at +128, primitive type at +136.
- 136–155 distinct vertex/pixel shader pairs; ~110–125 distinct pass records. One pair draws
  ~530–600 times a frame (about a third of all draws); the top 24 pairs cover ~78%.
- Pass records start with a shared pointer (effect or material type) and hold pointers to
  their parameter blocks at +148, +160 and +180.

### N1: the grass material

- The most-drawn pair is the grass (vertex shader ucode hash C6C15B4E607AB3AE, pixel
  94732077A799E1F4): one patch of clumps per draw, as a triangle strip. Its vertex shader builds
  each blade procedurally (clump offsets by relative constant addressing, wind from a simulation
  texture, four shadow-map taps, SH lighting, fog).
- Per draw only c59–c77 (the patch frame in c60, c66 and c72, and other patch values) and pixel
  c33 change; every other constant is fixed through the frame.
- At the opening spot (Turnip T31v2, 1x, low shadows and reflections) skipping all grass took
  34.7 ms to 27.2 ms, so grass costs ~7.5 ms a frame, of which only ~2 ms is per-draw overhead.
- Reading run-time indexed constants through an oversized alias (so the driver stops copying
  the 4 KB range every draw) gave no gain in play.
- **Grass density** (kfp.grass_density, 25–100%) drops whole patches chosen by a hash of the
  patch frame, stable from frame to frame (99.7%): 28.0 ms at 100%, 26.0 at 50%, 25.0 at 25%.
  Drawing only part of each patch's strip saved less (26.8 and 26.4).
- The rest of the cost is the shading itself, mostly in the near patches, so native grass aims
  at one instanced draw with cheaper per-vertex work (one shadow tap, lighting per clump).

### How it plugs in

- Hybrid: hooks on the node render functions. For a node type the native renderer handles,
  the hook records a native draw and skips the game's D3D calls for it; anything else (menus,
  HUD, movies, particles at first, unknown materials) still goes through the emulated path.
  One setting switches it off; per-material fallback if a permutation is unknown.
- Native draws go into the same deferred command stream as the emulated ones, in order, into
  the same render target images, so passes, resolves and post effects keep working.
- Textures come from the existing texture cache (already untiled and converted); vertex and
  index data from the shared guest-memory buffer, read and byte-swapped in the vertex shader
  (measured cheap: +1 ms for 2,200 draws).
- Per-draw data: world matrix and material index in push constants; materials, lights, fog and
  camera in buffers bound once per pass.

### Stages

| | What | Check |
|---|---|---|
| N0 | Hooks that log nodes per frame at the spot: types, meshes, material permutations, parameters | Counts match the ~2,230 draws; list of permutations in use |
| N1 | Static opaque meshes with diffuse texture + fog, native, everything else emulated | Side by side with the switch; fps at the spot |
| N2 | Full material uber-shader: lights, normal/specular maps, texture transforms, shadow map | Screenshot comparison per material |
| N3 | Skinned characters (BoneArrayWorld) and morph meshes | Po, Shifu, enemies |
| N4 | Shadow-map and reflection passes native | Shadows and water |
| N5 | Particles, then remaining node types | Effects |

Each stage keeps the emulated path as the reference, and is reviewed before the next.
Expected at the spot once N1–N3 cover most draws: roughly 33 → 22–25 ms (40+ fps); 60 also
needs the render-scale fix or LOD/draw-distance cuts.
