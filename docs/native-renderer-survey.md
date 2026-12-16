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

## Estimate

| Stage | Work |
|---|---|
| 2. Device state map | name the device fields the flush writes; compare against the register log |
| 3. Draw path for menus | hooks, state translation, render targets, resolves as copies |
| 4. Opening area | MSAA reflection, shadow map, bloom chain, EDRAM tricks |
| 5. Adreno tuning | render pass merging, descriptor caching, scaling and FSR |
| 6. All levels | test and fix |

Stages 2 and 3 are the riskiest; once menus draw natively, the rest is mostly cases.
