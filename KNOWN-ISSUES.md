# Known issues

Things we know are broken or weird. All of it was seen on a Pixel 10 Pro (PowerVR DXT-48-1536) with Google's stock kernel driver (DDK 25.3@6908880), as of 2027-01-02. Other devices may be better or worse. This file is generated, like the rest of our code.

## GPU, firmware and kernel driver
We can't fix these, only work around them at best.

- **The GPU can freeze under heavy load.** With six test processes at once it sometimes stops starting jobs, the screen hangs, and only a reboot helps. The stock Vulkan driver does it too. We don't know the exact trigger. We have not seen it in a normal app, but we haven't tested many.
- **Protected (DRM) and normal work can crash the firmware.** Seen once, on an older build. We fixed two bugs of ours that probably caused it, but never managed to trigger it again to be sure.
- **Shader clock restarts** whenever the GPU powers down, so only compare values taken close together. Same on stock.
- **Camera chroma isn't filtered.** When YUV images are sampled, the hardware always takes the nearest chroma sample.

## Missing in hardware, so we emulate it
It works, but it costs speed. Only apps that use it pay.

- **Conservative rasterization:** we grow the triangles in the shader. With 240,000 tiny triangles that is about 7x slower than normal, 8x with geometry shaders and 20x with tessellation. Triangles don't grow if:
  - the vertex or tessellation shader uses transform feedback
  - a tessellation shader writes the layer, without a geometry shader
  - the draw is wireframe, or lines or points to begin with
- After geometry or tessellation shaders, very thin triangles in extreme perspective can also get slightly wrong inputs, and sharp corners can cover too much if the app uses cull distances or more than 4 clip distances.
- **Sparse residency codes:** each texture read that asks for one takes two. Reads that filter across the edge of a missing block count as missing. So do custom border colors whose red and green differ.
- **Unbound sparse memory** doesn't read as zero. It returns whatever was last written to an unbound part, even by another app. A write to a read-only page hangs the GPU job, so it has to be writable for now.
- **Viewport index from vertex shaders:** the draw is repeated for each viewport. A triangle whose corners pick different viewports disappears, and overlapping viewports are not drawn in order.

## Broken or limited
- **Fragment shader interlock with MSAA:** pixel interlock without per-sample shading can lose updates where two triangles share a pixel but no samples. The hardware only orders fragments by sample, and we have no fix yet. 64 conformance tests fail because of it (`dEQP-VK.fragment_shader_interlock.basic.*.pixel_*.4xaa.no_sample_shading.*`). Sample interlock and rendering without MSAA are fine.
- **RAW10 and RAW12 camera buffers** are not supported. 120 conformance tests fail because of it. Stock reports them as RGBA8, which is wrong too. We want to support them at some point.
- **Protected memory:** geometry shaders and transform feedback don't work in protected command buffers.
- **BC6H and BC7** are read from a decoded copy, so they use more memory, and sparse residency doesn't work with them.
- **Unaligned RGB8 and RGB16 texel buffers** with more than 65,536 elements can return up to 3 texels from just past their end, instead of zero.
- **Tessellation together with geometry shaders is slow**, about 1 million triangles per second.
- **Some huge shaders compile slowly**, up to 45 seconds in the worst test.
- **DDK 26:** sparse binding and compute preemption are only done for DDK 25.3.

## Not there
- **Min/max texture filtering:** not in hardware as far as we can tell, we are looking into emulating it.
- **D3D12 feature level 12_0 and up:** vkd3d-proton needs min/max filtering and unbound sparse memory that reads as zero for it. Until then it is 11_1.
- **Mesh shaders, ray tracing, depth bounds tests and 64-bit floats.**

Full list of features and tests: [VULKAN_1_4.md](VULKAN_1_4.md).
