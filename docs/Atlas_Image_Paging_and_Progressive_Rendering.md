Atlas Image Paging & Progressive Volume Rendering

Overview

- Goal: Interactively visualize massive 3D images on commodity GPUs by treating the dataset as a virtual, multi‑resolution volume and paging only the on‑screen bricks to GPU memory.
- Technique:
  - Multi‑resolution brick pyramid (power‑of‑two in x/y/z) provides per‑pixel level‑of‑detail. The renderer chooses the coarsest level that matches the pixel footprint along the ray to minimize overdraw while preserving detail.
  - Demand paging via a lightweight GPU page‑directory + page‑table addressing scheme maps logical bricks to a compact 3D atlas texture with small padding to avoid seams. Unmapped bricks are discovered on the fly and queued for upload.
  - Progressive refinement: per‑pixel rays remember their resume state (accumulated color and ray length). Each round fills newly available bricks and continues integration without redoing completed work.
  - Multi‑channel support: channels render into layer arrays and are merged with depth‑aware, premultiplied compositing; MIP/Local‑MIP use a max‑projection merge path.
  - Deterministic invalidation and precise depth: alpha‑premultiplied outputs and explicit gl_FragDepth ensure stable blending across passes and with the compositor.
  - Scales beyond VRAM/RAM: working set is bounded by the visible bricks; background I/O uploads and LRU caching keep memory usage within budgets.

Scope

- This document details the Atlas image paging and progressive volume rendering pipeline across OpenGL and Vulkan backends, from ingesting images to progressive full‑resolution rendering. It focuses on the filter/renderers, image cache layout and updates, the block‑ID discovery pass, and how progressive rounds converge to a full‑resolution result.
- Relevant code: `src/atlas/` (filter, renderers, cache), `src/img/` and `src/atlas/zimgpack.*` (I/O and tile management), scratch resource pool, and shaders listed in `src/atlas/CMakeLists.txt`.
- Each render engine remains bound to one GPU device. Interactive rendering and untiled captures run on the canonical
  engine and its selected device.
- For a fixed-size capture that spans multiple tiles, an explicitly configured compatible Vulkan device set is served by
  a private `Z3DRenderingEngine::ZVulkanTileWorkerPool` owned by the canonical engine. The canonical adapter renders tiles
  only when it is in that set. Every selected noncanonical adapter has a private render engine on its own rendering thread.
- Paging state, residency, and GPU resources remain local to each engine. The private pool publishes the canonical render
  state to its worker engines, distributes tile descriptors, and assembles the completed tiles. See
  [VULKAN_MULTI_GPU_DESIGN.md](VULKAN_MULTI_GPU_DESIGN.md) for the tile-worker contract.

Quick Reference — Addressable Max Size (cubic/isotropic estimate)

| Block size flag | Interior B (= flag − 4) | D_ID_max (32-bit ID bound) | D_PD_max (page-dir bound) | Dominant |
| --- | ---:| ---:| ---:| --- |
| 64  | 60  | ≈ 93,284 | 2,620,800 | 32-bit ID |
| 128 | 124 | ≈ 192,787 | 5,416,320 | 32-bit ID |
| 256 | 252 | ≈ 391,793 | 11,007,360 | 32-bit ID |
| 512 | 508 | ≈ 789,805 | 22,189,440 | 32-bit ID |

Notes: D_ID_max ≈ B · c, where c = cbrt(((2^32 − 1) · 7)/8) ≈ 1,554.733553; D_PD_max = B · 32 · floor(2048/1.5) = B · 43,680. These values assume a cubic image and isotropic 2× LODs; rectangular or anisotropic datasets are checked by summing the actual per-level brick counts.

Key Components

- Filter and renderers
  - `Z3DImgFilter` routes image rendering into opaque/transparent paths and manages parameters/cuts, progressive mode, and per‑eye targets.
    - File: src/atlas/z3dimgfilter.h:24
    - File: src/atlas/z3dimgfilter.cpp:1143
  - `Z3DImgRaycasterRenderer` renders volumes (and 2D images with transfer functions). Owns progressive state and entry/exit passes.
    - File: src/atlas/z3dimgraycasterrenderer.h:24
    - File: src/atlas/z3dimgraycasterrenderer.cpp:607
  - `Z3DImgSliceRenderer` renders explicit 2D plane slices sampled from 3D textures with colormaps.
    - File: src/atlas/z3dimgslicerenderer.h:17
    - File: src/atlas/z3dimgslicerenderer.cpp:256
  - `Z3DTextureAndEyeCoordinateRenderer` renders clipped volume faces to a 2‑layer entry/exit 2D array texture.
    - File: src/atlas/z3dtextureandeyecoordinaterenderer.h:8
    - File: src/atlas/z3dtextureandeyecoordinaterenderer.cpp:1
- Image and caches
  - `Z3DImg` manages per‑channel textures and the 3D paging cache (page directory, page table cache, image cache) for full‑resolution rendering.
    - File: src/atlas/z3dimg.h:31
    - File: src/atlas/z3dimg.cpp:1
  - `ZImgPack` provides tiled/pyramidal I/O, min/max, and async region reads used to populate cache bricks.
  - File: src/atlas/zimgpack.h:1
  - File: src/atlas/zimgpack.cpp:1
  - Large non‑pyramidal sources (>1GB) now default to index‑only pyramids. On open, no global min/max or downsampled images are built; instead, tile descriptors (512×512 XY tiles at powers‑of‑two ratios, Z=1) are precomputed without reading image data. Actual tile data is read on demand when tiles are displayed or used by paging. This eliminates long “open” stalls while preserving progressive 3D later. Feature flag: `--atlas_imgpack_defer_pyramidal`.
  - Quick window for float data: when full min/max is unavailable, Atlas samples a few base‑ratio tiles to estimate a percentile‑based display window (default 1%–99%). Flags: `--atlas_imgpack_quick_window_enable`, `--atlas_imgpack_quick_window_lower_p`, `--atlas_imgpack_quick_window_upper_p`, `--atlas_imgpack_quick_window_tiles_per_axis`, `--atlas_imgpack_quick_window_sample_step`, `--atlas_imgpack_quick_window_max_samples`.
- Scratch resources
  - `Z3DScratchResourcePool` leases FBOs/GPU images for block‑ID, entry/exit, layer arrays, and raycast accumulators.
    - File: src/atlas/z3dscratchresourcepool.h:1

Data Organization (ZImg & ZImgPack)

- ZImg (core image container)
  - Metadata: `ZImgInfo` stores `width`,`height`,`depth`,`numChannels`,`numTimes`, voxel type/size (`voxelFormat`,`bytesPerVoxel`,`validBitCount`), physical voxel sizes (`voxelSize*` + unit), channel names/colors, and timestamps.
    - Definitions and defaults: src/img/zimginfo.cpp:7, 140
  - Memory layout: contiguous per time frame with helpers `timeData`,`channelData`,`planeData`,`rowData`,`data(x,y,z,c,t)`. Copy loops in `crop(...)` reflect a row‑major `[t][c][z][y][x]` stride.
    - Crop implementation: src/img/zimg.cpp:765
  - Creation/wrapping: construct from `ZImgSource` (single file, list/sequence, multi‑scene) or wrap external memory (`wrapData(...)`) without copying; ownership flags avoid double‑free.
    - Wrapping: src/img/zimg.cpp:704, 723
  - Type/range utilities: `setVoxelFormat<T>()`, `dataRangeMin/Max<T>()`, and `validBitCount` to represent packed ranges.
    - Helpers: src/img/zimginfo.cpp:148, 182
  - Regions/transforms: `crop(ZImgRegion)`, `extractPlane/Row/Col/Voxel`, `resizedImg(...)`, conversions/normalize to 8/16‑bit or float for texture creation.
    - ROI ops: src/img/zimg.cpp:765, 941

- ZImgPack (pyramids, tiles, async I/O)
  - Purpose: organize large datasets into a multi‑resolution tile hierarchy with fast sub‑region reads and per‑block maxima.
  - Pyramidal ratios and tiling: base tile `m_tileSize=512`; `buildPyramidal()` fills `m_pyramidalRatios` and `m_allTiles`; map `m_rtToTileIndice` indexes tiles by `(xyRatio,zRatio,t)`; an R‑tree (`m_rtToTileBoxRTree`) accelerates spatial queries.
    - Structures: src/atlas/zimgpack.h:300–366
  - Async region reads: `readRegionToImgAsync(xyRatio,zRatio,sx,sy,sz,c,t,resInfo,displayMin,displayMax)` returns a shared ZImg aligned to requested ratios; `readTileToImgAsync(...)` supports per‑tile loading.
    - APIs: src/atlas/zimgpack.h:176, 190
  - `isEmptyBlock(...)` skips bricks whose known source maximum is at or below the display minimum.
  - Viewport helpers: `retrieveCoveredImgs`/`retrieveCoveredMIPImgs` select tiles intersecting a viewport at a scale and z/t; `needUpdate(...)` decides when to refresh.
    - APIs: src/atlas/zimgpack.h:124, 148, 170

readRegionToImgAsync — Semantics and Contract

- Purpose
  - Assemble a rectangular sub‑region of the dataset at a requested pyramid level into a contiguous `ZImg`, normalizing or converting intensities to the requested output format, with caching and early‑out for empty blocks.
  - See [ZImgPack::readRegionToImgAsync](../src/atlas/zimgpack.cpp).
- Inputs
  - `xyRatio`, `zRatio` (≥1): requested downsample factors in XY and Z for this read, typically `m_levelScales[level].x` and `.z` from `Z3DImg`.
  - `sx`, `sy`, `sz`: region origin in the requested level’s voxel coordinates. In base (full‑res) coordinates, the read box is
    `[sx·xyRatio, (sx+W)·xyRatio) × [sy·xyRatio, (sy+H)·xyRatio) × [sz·zRatio, (sz+D)·zRatio)`, where `(W,H,D)=resInfo.(width,height,depth)`.
  - `sc`, `t`: channel and time index.
  - `resInfo`: desired output image description (dimensions and voxel type). For the paging pipeline, `(W,H,D)` usually equals the brick interior plus padding.
  - `displayRangeMin/Max`: used to normalize/convert intensities and to short‑circuit bricks known empty by threshold.
- Algorithm
  1) Emptiness and region cache
     - The pack tracks source maxima by level, origin, extent, channel and time. Return an empty brick when the known maximum is at or below the display minimum.
     - Cached results also depend on the output format and display range. A memory or disk hit can restore the original maximum for later range edits. Never estimate a missing maximum from clipped pixels.
     - For a completed file-backed integer brick with one channel and time point, Atlas can cache just the source maximum when it is at or below the minimum. A damaged record is a miss. Lowering the threshold below the peak requires pixel data again. Missing remote chunks and interrupted reads cannot establish a persistent empty result.
  2) Choose available pyramid ratio
     - Compute `readRatio = readRatioOf(xyRatio, xyRatio, zRatio)` to select the finest prebuilt pyramid not exceeding the requested ratios in any axis.
     - File: src/atlas/zimgpack.cpp:1432
  3) Tile query and assembly
     - Query the per‑ratio R‑tree for tiles intersecting the base‑space bbox `[sx·xyRatio, (sx+W)·xyRatio) × ...` at time `t`.
     - Allocate a temporary result `tmpResInfo` with dimensions `ceil(W·xyRatio/readRatio.x) × ceil(H·xyRatio/readRatio.y) × ceil(D·zRatio/readRatio.z)` at the source voxel type.
     - For each tile, load from `ZImgCache` and paste into the result at
       `start = round((tileCoord/ratio − s)·(xyRatio/readRatio))` per axis.
     - Files: src/atlas/zimgpack.cpp:912–934, 960–974
  4) Measure any unknown maximum over the assembled source region before conversion or resizing. Stop here if the brick is empty at the current threshold.
  5) Intensity mapping and resizing
     - If voxel type matches `resInfo` but display range or valid bits differ, call `normalize(displayMin,displayMax)`; otherwise convert to `resInfo` with `convertTo(...)`.
     - If assembled dimensions differ from `(W,H,D)`, resize with cubic interpolation (optional multithreaded path controlled by `--atlas_readRegionToImg_use_multithreaded_resize`).
     - Files: src/atlas/zimgpack.cpp:994–1020
  6) Cache the completed region and return its pixels. File-backed integer bricks for one channel and time carry their source maximum. Floating-point reductions stay local to the pack.
- Guarantees and notes
  - Returns `nullptr` when: no tiles intersect the query box, or the block is empty under the provided threshold.
  - Honors `folly::CancellationToken` at multiple checkpoints (before/after potentially long operations).
  - Local paging reads run on the global CPU executor. Bricks that need the same source tile
    at the same time share its decode. Copy cached pixels directly when the destination
    is disjoint, including clipped mosaic spans. Where writes overlap, a cache miss and
    subsequent hits in the same group must be copied in source order.
  - The returned image exactly matches `resInfo` dimensions and type; the pipeline passes `(W,H,D)=imageBlockExtent()` and `sx,sy,sz` offset by half padding so the atlas receives padded bricks.
  - Region and tile caches (`ZImgRegionCache`, `ZImgCache`) avoid redundant IO and assembly across frames.

Tile → Brick → Atlas (Diagram)

The following ASCII sketch shows how a requested brick region is assembled from ZImgPack tiles and written into the GPU image cache atlas via the page table mapping.

```
Dataset (pyramid levels)
  Level L (xyRatio = 2^L, zRatio = 2^L):
    +------------------------------+   +------------------------------+
    | 512×512 tiles over XY (per Z)| … | 512×512 tiles over XY (per Z)|
    +------------------------------+   +------------------------------+

Requested brick @ level L
  Base-space box:
    X: [sx·xyR, (sx+W)·xyR)
    Y: [sy·xyR, (sy+H)·xyR)
    Z: [sz· zR, (sz+D)· zR)

  ┌─────────────── query R-tree ────────────────┐
  │   Tiles intersecting the base-space box     │
  └────────────────────────┬────────────────────┘
                           │  paste at offsets rounded from
                           │  (tileCoord/ratio − s)·(requested/readRatio)
   assemble tiles → tmp ZImg (ceil(W·xyR/readRx) × ceil(H·xyR/readRy) × ceil(D·zR/readRz))
                           │ normalize/convert to output `resInfo`
                           │ resize to exact (W × H × D) if needed
                           ▼
                    Brick buffer (with pad)

Logical key (x,y,z,L) → PageTableEntry.xyz = atlas slot
                  └──> write brick via updateSubImage into `image_cache`
```

SVG Diagrams

- Multi‑Level Paging System: ![](diagrams/multilevel_paging.svg)
- Tile → Brick → Atlas: ![](diagrams/tile_brick_atlas.svg)
- Dynamic Paging Sequence: ![](diagrams/dynamic_paging_sequence.svg)


Image Management

- Source and scaling
  - `Z3DImg` wraps a `ZImgPack` source and first determines whether the full dataset fits GPU-resident rendering via `Z3DGpuInfo::getDataScaleForTexture(...)`. Inputs are treated as downsampled/paged only when they exceed the current GPU texture-size or memory constraints.
    - See `Z3DImg::Z3DImg` and `Z3DImg::setScale` in `src/atlas/z3dimg.cpp`.
  - For paged 3D volumes, `--atlas_3d_preview_max_dimension` limits the fast preview independently of the GPU-fit scale. It does not affect `Z3DImg::isVolumeDownsampled()`.
  - Effective preview volume dimensions and spacing are recorded as `m_volumeDimension` and `m_volumeSpacing`. Downsampled status governs fast vs. progressive path.
- Channels and textures
  - `Z3DImg::setChannelDisplayRanges()` maps each channel's display range to R8 for both the resident
    volume and the paged preview. When the source is already in RAM and fits at native
    resolution, it reads only the channels that need new pixels. For cached 8-bit previews
    it shares the original pixels when all source channels are available and use the full
    range. Otherwise it builds separate channel images from the original intensities.
  - For a local image, editing a range invalidates the preview texture and page mappings
    only for the affected channels, even if a change of CPU storage replaces other views.
    A Neuroglancer preview refreshes every channel because a missing chunk can become available.
  - Array layer limits cap the channel count. `Z3DImg::channelTexture()` creates each
    OpenGL texture on demand and refreshes it when the channel's generation changes.
    Large volumes and previews upload in groups of complete planes through a bounded
    pixel unpack buffer. Each channel retains its existing texture format and sampler.
  - `Z3DImg::switchRendererBackend` drops the old uploader and context-bound textures. Even when both
    backends use the same grid, the new textures start empty and require fresh page mappings.
- Paging caches
  - The page-table block is 32 × 32 × 32. Padded image bricks include a two-texel halo on each side,
    leaving an interior edge of `atlas_image_block_size - 4` for the selected block size.
  - `Z3DImgFilter` supplies a `Z3DPagingCacheBudget` at image creation and on backend switches. Each Vulkan
    worker chooses its tier from the smaller of the canonical memory capacity and its effective residency
    budget. Each texture is also bounded by that worker’s `maxMemoryAllocationSize`. OpenGL retains its
    physical memory tiers and the explicit byte override.
  - `Z3DImg::rebuildPagingCaches` fits whole blocks within each byte limit and the existing texture edges
    of 512 for the RGBA32UI page table and 2,048 for the R8 image cache. It uses the smallest grid that
    covers the hierarchy when possible. Otherwise, the largest fitting grid holds a working set and
    subsequent rounds can load the remaining blocks. The logical page directory and block-ID range
    always cover the complete hierarchy.
  - Vulkan allocates each channel's page directory and page table at attachment. Its R8 brick
    cache is acquired on demand. Allocation runs outside the uploader lock because the memory
    manager can reclaim another image's backing and synchronously invalidate its mappings.
  - When Vulkan reclaims a whole R8 cache, the next allocation can shrink to fit the channel’s peak
    request and distinct uploaded bricks. Only power-of-two grids shrink, preserving interpolation.
    A larger request can restore the configured capacity before the fill. Atlas discards old physical
    mappings and keeps known-empty pages because volume discovery can skip them.
  - Each rebuild resets channel demand and slot managers, clears page data and advances the metadata generation.
  - Level metadata (`m_levelScales`, `m_imageDimensions`, `m_pageTableDimensions`, `m_pageDirectoryDimensions`, `m_pageDirectoryBases`, `m_posToBlockIDs`) is computed in `setScale(...)`.

Dynamic Block Construction & Eviction (On‑Demand Paging)

- Discovery
  - Slice and raycaster shaders generate block IDs. OpenGL collects them on the CPU. The default Vulkan path compacts them on the GPU before readback. Both pass the resulting IDs to `Z3DImg::updateAndUploadPageDirectoryCaches(...)`.
- Mapping a block ID to cache actions
  1) Determine pyramid `level` from `m_posToBlockIDs` thresholds and compute `pageTableEntryKey=(x,y,z,level)`.
  2) Locate the page‑directory entry: `pageDirectoryEntryKey = pageTableEntryKey / m_pageTableBlockSize`, then `coord = m_pageDirectoryBases[level] + key.xyz`.
  3) Ensure the page‑table block is mapped. If unmapped, allocate an LRU slot via `insertPageTableBlockToCache(...)`, zero the corresponding region in the CPU page‑table array, and set the page‑directory entry to `(cachePos, 1)`.
     - Insert page‑table block: src/atlas/z3dimg.cpp:825
  4) Decide emptiness. Using `isImageBlockEmpty(...)`, test the brick region in the source at `(blockImagePos = pageTableEntryKey * m_imageBlockSize)`, expanded by half‑pad on each side. If empty, write `m_emptyPageTableEntry` to the page‑table entry and continue.
     - Emptiness check: src/atlas/z3dimg.h:286
  5) Queue the remaining bricks. OpenGL uses subimage uploads or a PBO for larger transfers.
     Vulkan first restores converted R8 bricks from matching host copies. The image, channel, `(x,y,z,level)`,
     display range, source sampling scale and padded extent must match. A range edit can change the bytes at
     the same coordinates, while eviction of a GPU slot leaves the conversion valid. The uploader holds
     a shared reference to each matching brick until the batch completes. It copies the pixels directly
     into staging without allocating a temporary host buffer for each restore.
  6) Workers fetch missing padded bricks through `ZImgPack::readRegionToImgAsync`. After uploading a full
     batch of host copies, Vulkan can start up to one batch of local reads alongside further restores.
     The render thread queues host copies first, then consumes results in request order, skipping empty
     or failed reads. A partial batch of restored bricks can share a transfer with newly read bricks.
     Only the render thread assigns LRU slots and updates page entries.
  7) `ZVulkanPagedImageBlockUploader` groups disjoint slots by staging capacity. `ZVulkanTexture::uploadR8Blocks`
     copies each group with one synchronous submission. Read workers can continue during the transfer.
     Once the content is ready, publish the full directory. Vulkan copies changed table regions together
     when the GPU still holds the preceding generation. Otherwise it restores the entire table.
     Cancellation discards the pending batch and keeps completed slots. The next binding refreshes metadata
     if a table or entry changed. Releasing temporary reservations alone leaves the generation unchanged.
- Eviction bookkeeping
  - When a page‑table block is evicted by its LRU, the old page‑directory entry `.w` is reset to 0 and the CPU page‑table array region is zero‑filled.
    - Page‑table eviction handling: src/atlas/z3dimg.cpp:825
  - When an image block is evicted, its page‑table entry `.w` is cleared and the owner page‑directory `.w` (mapped‑brick count+1) is decremented.
    - Image‑block eviction handling: src/atlas/z3dimg.cpp:879
  - Cancellation or partial progress is reconciled by verifying and, if necessary, fixing `.w` counters in `checkPageSystemError(...)`.
    - Consistency check/repair: src/atlas/z3dimg.cpp:1360

High‑Level Flow

1) Ingest data and initialize image state
2) If rendering a volume: render entry/exit texture for clipped bounds
3) Choose fast vs full‑resolution mode:
   - Fast: Raycast the downsampled volume (or 2D) directly and (optionally) merge channels
   - Full‑res progressive: Discover needed bricks via a block‑ID pass, upload missing bricks into the 3D caches, then raycast per channel into a layered RT and merge; repeat rounds until converged
4) Composite into the filter’s per‑eye targets for the compositor

1) Image Ingest and Management

- `Z3DImgFilter::setData(...)` constructs a `Z3DImg` with channel display ranges; wires parameters; sets “Full Resolution Rendering” enabled only when the volume is downsampled.
- `Z3DImg` uses physical fit limits to decide whether to page. The cache budget affects resident block
  counts independently of preview resolution and LOD selection.
  - Level scales and block ID mapping arrays (`m_levelScales`, `m_posToBlockIDs`, `m_imageDimensions`, `m_voxelWorldSizes`) are computed in `Z3DImg::setScale`.
- Per‑channel textures (GL) are created lazily on first use.
  - File: src/atlas/z3dimg.cpp:140
- Paging cache (GL) consists of:
  - Page Directory (3D RGBA32UI): maps page‑table blocks and counts mapped bricks: `m_channelPageDirectories` + texture
  - Page Table Cache (3D RGBA32UI): per‑block entry mapping into the image cache, or empty flag: `m_channelPageTableCaches` + texture
  - The R8 image cache stores padded bricks in `m_channelImageCacheTextures`.
  - `Z3DBlockCache<glm::uvec4>` manages the page-table and image slots with LRU eviction.
  - `pageDirectorySize()`, `pageTableCacheSize()`, `imageCacheSize()` and `imageBlockSize()` in
    `src/atlas/z3dimg.h` expose the dimensions used for texture creation and shader addressing.
- `Z3DImg::switchRendererBackend` releases GL textures on entry to Vulkan. On return to GL,
  `ensureGLPagingTexturesForChannel` creates fresh textures from the reset CPU metadata.

2) Entry/Exit Pass (Raycaster only)

- For raycasting, the clipped volume surface is rendered twice into a 2‑layer 2D array texture (RGBA32F): back faces to layer 1 (exit), front faces to layer 0 (entry).
  - Prepare: `Z3DImgRaycasterRenderer::prepareEntryExit(...)`
  - File: src/atlas/z3dimgraycasterrenderer.cpp:1506
- Implementation uses `Z3DTextureAndEyeCoordinateRenderer` with culling toggled to generate entry and exit texels.
  - File: src/atlas/z3dtextureandeyecoordinaterenderer.cpp:1

3) Fast Path (Downsampled)

- Raycaster (single or multi‑channel):
  - `m_scRaycasterShader` binds entry/exit and volume + transfer function; for >1 channels, render per channel into a layer‑array RT and merge with `image2d_array_compositor.frag`.
  - Files: src/atlas/z3dimgraycasterrenderer.cpp:1486, 1626
- Slice renderer (plane slices with colormaps):
  - `m_scVolumeSliceShader` binds per‑channel volume + colormap; for >1 channels, render into a layer‑array RT and merge.
  - Files: src/atlas/z3dimgslicerenderer.cpp:386, 439

4) Full‑Resolution Progressive Path

When the volume is downsampled (`Z3DImg::isVolumeDownsampled()`), enabling “Full Resolution Rendering” switches to a progressive pipeline:

4.1) Block‑ID Pass (discover required bricks)

- Purpose: Find which bricks are traversed by rays for the current view, so they can be uploaded to the image cache.
- Slice of 3D:
  - Shader: `image3d_slice_with_transfun_blockID.frag`
  - For each channel, render the current slice mesh into one attachment. Vulkan uses R32UI for both slices
    and planar cuts. OpenGL keeps RGBA32UI. Exclude the 0 and UINT_MAX
    sentinels. Keep the IDs of known-empty bricks so their page tables remain mapped during the draw. An empty
    brick samples the zero entry of the transfer function. For unmapped bricks the slice shader samples the resident preview.
  - Files: src/atlas/z3dimgslicerenderer.cpp:268, 304, 315
- Volume discovery starts at ray entry and uses the saved depth to resume unfinished rays.
  Vulkan normally marks a global bitset directly in compute. OpenGL and the
  Vulkan raster path write IDs into RGBA32UI attachments.
- OpenGL and Vulkan compute can share the sorted first-round requests for one volume and eye.
  Both mapped and unmapped pages generate requests. Skip reuse if either channel knows of
  empty pages, since a ray skips those IDs. Check again before each fill, which can identify
  new empty pages. Match the extent and per-ray request limit.
  - OpenGL can stop reading attachments at cache capacity, so it reuses only smaller lists.
    Vulkan compute collects all IDs for the requested groups before selecting a cache window.
    Retain the sorted IDs and group counts even when demand exceeds capacity. Apply any MIP
    resident preference to a private copy using the current channel and remaining round budget.
  - Analytic rays can reuse the last list across frames when the ray setup, sampling and level
    geometry match exactly. A per-ray request limit can leave a list incomplete. Preserve that
    status so the next round still discovers the rest of the ray.
  - With rasterized entry and exit points, share only complete lists within a refinement cycle.
  - Always run the usual page fill for each channel, even after a display-range edit or eviction.
    Later rounds resume from channel-specific depths and always discover their own requests.
- Vulkan can also populate the bitset from raster targets, including slice and planar requests.
  Both paths emit the same unique ID list. Keep occupancy separate from the set of requested IDs
  when deciding whether another pass is needed. See the [developer guide](DEVELOPER_GUIDE.md)
  for alternate methods.

4.2) Upload Missing Bricks and Update Caches

- API: `Z3DImg::updateAndUploadPageDirectoryCaches(missingBlockIDs, c, cancellationToken, bt)`
  - File: src/atlas/z3dimg.cpp:518
- Algorithm outline:
  1) For each block ID, compute its level and pageTableEntryKey (x,y,z,w) using `m_posToBlockIDs` and level thresholds.
  2) If the page table block is not mapped: allocate it (LRU) via `insertPageTableBlockToCache`, zero its entries, update the page directory entry and count. File: src/atlas/z3dimg.cpp:825
  3) If the brick is empty by threshold (`isEmptyBlock`), mark the page table entry as `m_emptyPageTableEntry`.
  4) Otherwise, stage a pendingTask for the brick.
  5) Read bricks asynchronously. In `Z3DImg::readAndUploadImageBlocksGL`, batches below the
     configured threshold stream directly from the CPU queue. Other batches stage the completed
     reads in an OpenGL pixel unpack buffer. If staging fails, unbind the buffer before passing
     client pointers to `updateSubImage`. With the buffer bound, OpenGL interprets them as offsets.
  6) Invalidate/evict victims: `insertImageBlockToCache` updates the page table entry to point at the new atlas position; evicted bricks clear their page table entry and decrement the owning page directory counter
     - File: src/atlas/z3dimg.cpp:879
  7) Upload updated page directory and page table caches to GPU textures if any changes occurred
     - File: src/atlas/z3dimg.cpp:740
 8) Validate invariants; fix soft inconsistencies after cancellations
     - `checkPageSystemError(...)`: src/atlas/z3dimg.cpp:1296

Dynamic Paging Sequence (Diagram)

The sequence below sketches one progressive round from discovery to rendering. Solid arrows denote calls; dashed denote data.

```
Renderer(GL)        Z3DImg                 ZImgPack             CPU Pool                GPU
    |                 |                      |                     |                      |
    | Block-ID pass   |                      |                     |                      |
    |<-- IDs (CPU) ---|                      |                     |                      |
    | updateAndUploadPageDirectoryCaches()   |                     |                      |
    |---------------->|  for each ID:        |                     |                      |
    |                 |  ensure page-table   |                     |                      |
    |                 |  block (LRU map)     |                     |                      |
    |                 |-- empty? mark+skip --|                     |                      |
    |                 |  co_await readRegionToImgAsync(xyR,zR,sx,sy,sz,sc,t,resInfo,DR)  |
    |                 |---------------------->|  pick readRatio;   |                      |
    |                 |                      |  query R-tree      |                      |
    |                 |                      |-- spawn tile tasks ----->(parallel)        |
    |                 |                      |<- assemble tmp ZImg -----(join)----------- |
    |                 |<----- shared<ZImg> ---|                     |                      |
    |                 |  upload updateSubImage to image_cache ---------------------------> |
    |                 |  update page table + directory ---------------------------------> |
    |<----------------|  return when all IDs handled                                      |
    | Raycast from entry or resume from the previous result ----------------------------> |
    | Retain the result for the next round or merge the completed channel                 |
```

Cache Structures and Semantics

- Page Directory (3D RGBA32UI per channel)
  - xyz: origin of the mapped page‑table block inside the page table cache
  - w: 0 (unmapped); 1..N (#mapped bricks + 1); `m_emptyFlag` for “empty page directory region” (rare, not yet used)
- Page Table Cache (3D RGBA32UI per channel)
  - xyz: origin of the mapped brick inside the image cache texture
  - w: 0 (unmapped); 1 (mapped); `m_emptyFlag` (brick known empty by min threshold)
- Image Cache (3D R8/R16/R32F per channel)
  - Stores bricks with padding (`m_imageBlockSizePad`) to avoid filter artifacts
- Managers (`Z3DBlockCache<glm::uvec4>`) provide LRU mapping from logical keys (page table keys or brick keys) to cache positions in their respective atlases.

Raycaster Progressive Accumulation (3D)

- Track the active channel, round and intermediate layers separately for each eye.
  Both backends start each channel with zero color and ray progress. The first draw needs
  one output. A resumed draw reads the previous color and depth while writing a second
  target, then keeps the new result. The scratch pool can reuse the old target.
- Interactive rendering draws a preview for each visible channel before refinement.
  A blocking full-resolution capture skips the preview raycast. Vulkan still clears every channel
  layer so intermediate merges can safely read channels that are waiting for their first draw.
  Both paths keep the resident preview texture available for coarse samples.
- Each round discovers bricks, fills missing pages and raycasts the active channel.
  When that channel finishes, merge its result into the channel layers and advance.
- Scheduling under cache pressure
  - A ray pauses at the first unavailable brick, although discovery can report several more bricks along that ray.
    Choosing only the smallest and largest IDs can leave the blocking brick out of every fill.
  - For `N` distinct requests and `C` physical slots with `N > 2C`, OpenGL and Vulkan start round `r` at
    index `(r * C) % N` of the ascending list. Round zero starts at the first ID. For a stable request set,
    every ID has a turn in the first `C` positions within `ceil(N / C)` rounds.
  - Requests awaiting a page table keep their places in each rotated window. The original request count still
    determines completion. Changing demand, page-table eviction and read failures can require additional work.
  - For Vulkan MIP, the first draw can favor resident bricks when complete demand fits in two fills and
    the required page tables are already mapped and can stay mapped. Later draws alternate sorted ends.
    As the request list shrinks, any blocker outside one end stays within reach of the other. Reserve
    two draws per possible request along a ray after the first draw. Other compositing modes can round
    intermediate colors differently when a ray pauses at a different brick.
- Completion
  - The fast preview and the discovery pass consume no raycast rounds. Count each full-resolution draw against
    the current visible channel of the current eye. Volume discovery uses the exact output grid
    because it reads ray depths and endpoints at the same pixel coordinates.
  - Each ray packs its requests consecutively in groups of four. OpenGL and Vulkan compute can
    stop at the first group in which no ray needs a fourth ID. Count repeated IDs before
    deduplication and exclude the coarsest-level marker. A full group can have a successor.
    Vulkan raster discovery has only group totals and still requires an empty group.
  - With a complete list, the draw can finish the channel when
    all requested pages were filled and discovery still describes the page tables. Eviction can invalidate
    known-empty bricks that volume discovery skipped. A volume with no requested IDs still needs a draw.
    Rays may sample the resident coarsest level or encounter known zeros that affect compositing.
  - An empty page represents zero intensity after display-range conversion. Discovery can omit its ID.
    Global MIP can skip the page, while Local MIP stops at the first zero after a qualifying peak.
    DVR, ISO and X-ray evaluate visible zeros at the usual sample positions without fetching a brick.
  - Vulkan associates the fill with the stream, eye, progressive generation, channel, round and page-cache
    generation. The filter submits the matching draw and merge before it yields to the compositor. See the
    [cache protection rule](DEVELOPER_GUIDE.md) for the lifetime across submissions.
    Finish volume refinement before paging slices that use the same cache.
  - Under a strict Vulkan memory budget, blocking captures check the texture footprint of both discovery
    and refinement before requesting bricks. If either estimate exceeds the budget, the export retries
    with smaller regions. Allocation overhead and other resident resources can still limit a capture.
  - When the round limit is reached, the first missing page ends the ray. Both shaders resolve the accumulated
    samples through the usual color and depth path. This needs no extra draw, page request or readback.
  - A failed read leaves the page unmapped for a later retry. Only a successful read or empty-block metadata
    may classify a brick as empty. After retries, interactive rendering shows the available data and posts
    a status-bar warning. A capture stops before writing the affected frame. On cancellation or capture failure
    the filter invalidates the affected eye and releases its progressive state.

Slice Progressive Accumulation (2D Slices from 3D)

- Show the fast preview first. For each channel discover all required bricks, fill the working set, draw the
  slices with the colormap or transfer function and merge the layers. Vulkan uses separate discovery and draw
  submissions within the same refinement step. The volume round limit does not apply.
- A slice samples mapped bricks at the requested level and known-empty bricks at intensity zero.
  Interactive views can use the resident preview where the slice exceeds cache capacity.
- For full-resolution captures, `Z3DImgFilter` reports an incomplete slice fill after the pass finishes.
  This also covers planar transfer-function rendering. Read failures and cancellation stop the capture.
  Only a capacity shortfall triggers `renderZ3DExportTile` to split the affected region and render it
  again. Children keep the full-frame projection and original border. Both eyes must finish before
  their parent is published. If a single pixel with its border still cannot fit, the capture fails.

Block‑ID Encoding and Mapping

- The CPU maps each 32-bit logical block ID to (x,y,z,level) with `m_posToBlockIDs[level]` and per-level dimensions, then to a page-table entry key.
- Uniforms for block‑ID and render shaders include:
  - `page_directory_bases`, `page_table_block_size`, `image_dimensions[level]`, `voxel_world_sizes[level]`, `image_block_size`, `pos_to_block_ids[level]`
  - For render: `image_address_to_normalized_texture_coord` and bound textures `page_directory`, `page_table_cache`, `image_cache`, and the base `volume`
  - Files: src/atlas/z3dimg.cpp:518, 531

Scratch Pool Usage

- All heavy render targets are acquired via `Z3DScratchResourcePool` and returned automatically when RAII leases go out of scope or are explicitly `release()`d.
  - Only raster discovery calls `acquireBlockIdRenderTarget(...)` (R32UI for Vulkan slices and planar cuts, RGBA32UI otherwise).
  - Entry/exit RT: `acquireEntryExitRenderTarget(...)` (2‑layer RGBA32F array)
  - Layer array RT: `acquireLayerArrayRenderTarget(...)` (color+depth arrays)
  - Raycast accumulators: `acquireRaycastAccumulatorRenderTarget(...)` (color + ray depth)
  - File: src/atlas/z3dscratchresourcepool.h:260
- Filter‑owned per‑eye outputs (opaque/transparent) are also leased from the pool and preserved until copied by the compositor.
  - Files: src/atlas/z3dimgfilter.cpp:960, 1440

Threading and Cancellation

- Rendering runs on the rendering thread; all GL work must occur on that thread (single context). CPU brick reads fan out to the global CPU thread pool and communicate results via async queues or coroutines.
- Long operations honor `folly::CancellationToken` so interactive changes can cancel progressive uploads and subsequent rounds.
  - Files: src/atlas/z3dimg.cpp:462, 1116; src/atlas/z3dimgraycasterrenderer.cpp:650

Invariants and Error Handling

- Fatal invariants (`CHECK`) protect assumptions across the engine:
  - Non‑null textures when binding
  - Size/format contracts for attachments
  - Valid mapping ranges and cache structure consistency (`checkPageSystemError`)
- Benign skips (e.g., no visible rendering, empty geometry) return early without crashing.

Tuning and Flags

- `--atlas_image_block_size`: starting brick dimension (64 default; supports 128/256/512); pad added internally to avoid
  seams. If the requested size would exceed the 32-bit block-ID address space, Atlas promotes to the next supported size
  that fits and logs the promotion; if none fit, loading fails with a clear 3D paging error.
- `--atlas_volume_rendering_maximum_round` sets the positive per-channel volume round limit (default 100).
- `--atlas_number_of_blocks_to_use_PBO_threashold`: threshold to switch to PBO upload path
- Vulkan cache tiers use the reported budget after applying `--atlas_vk_residency_budget_bytes`,
  `--atlas_vk_residency_budget_ratio` and `--atlas_vk_residency_budget_reserve_bytes`. A strict budget
  still applies to the total working set when textures are allocated. Use `--v=1` to compare the fit
  and preview scales with the logged `imageCacheSize` and `pageTableCacheSize`.

End‑to‑End: Z3DImgFilter Process()

- `Z3DImgFilter::process(eye)` orchestrates:
  1) Sync and optionally reset renderer progressive state on invalidation
  2) If an image is present, render via raycaster (fast or progressive)
  3) If slices are enabled, render slices (fast or progressive)
  4) Copy results from internal leases to the compositor via `Z3DTextureCopyRenderer`
  - Files: src/atlas/z3dimgfilter.cpp:854, 1125, 1440, 480

GPU‑Side Computation Details

This section details the per‑shader GPU computations and how they integrate into the pipeline above. It consolidates shader behavior, inputs/outputs, and the progressive loop.

Conventions

- Color writes use premultiplied alpha (rgb scaled by a) unless forced opaque.
- Depth mapping uses ze↔zw transforms with uniforms `ze_to_zw_a`, `ze_to_zw_b`: zw = a/ze + b.
- Transfer functions/colormaps are sampled by scalar voxel intensity in [0,1]. On OpenGL they are 1D textures; on Vulkan they are 2D Nx1 textures for MoltenVK/Metal portability.
- Vulkan dense single-channel slices select a capability-supported direct binding or the bindless fallback. Paged slices
  use their page-directory, page-table, cache, volume, and colormap bindings; see the Developer Guide's Slices Path.
- Progressive raycasting uses a color target and a ray-state target. The next sample can be anywhere
  in `[0, 1]`, including the exit face. A value above one marks a completed ray.
- Full‑res paging uses a page directory and page table cache (RGBA32UI) to address into an image cache atlas (R8/R16/R32F).

Entry/Exit Generation (ray endpoints)

- Vertex transforms positions and forwards 3D texcoords and eye‑space z.
  - src/atlas/Resources/shader/transform_with_3dtexture_and_eye_coordinate.vert:1
- Fragment writes `vec4(texCoord, eyeCoord.z)`.
  - src/atlas/Resources/shader/render_3dtexture_coordinate_and_eye_coordinate.frag:1
- Renderer draws back faces to layer 1 (exit), then front faces to layer 0 (entry) of a 2‑layer RGBA32F array.
  - src/atlas/z3dimgraycasterrenderer.cpp:1211

Fast Raycaster (downsampled, single‑channel shader)

- Performs front‑to‑back ray marching through a monolithic 3D `volume_1`.
  - src/atlas/Resources/shader/volume_raycaster_single_channel.frag:1
- Inputs: entry/exit, `volume_1`, `volume_dimensions_1`, `transfer_function_1`, `sampling_rate`, optional `iso_value`, `local_MIP_threshold`, and `ze_to_zw_*`.
- Computation: compute step from major axis; sample scalar; map via TF; scale alpha by 1/sampling_rate; composite via defined mode:
  - DVR: front‑to‑back alpha compositing with early termination at a≥1.
  - ISO: first sample near iso_value becomes a hard hit; resolves depth at that t.
  - XRay: additive accumulation.
  - MIP/LOCAL_MIP: track max scalar (optional local threshold early‑finish); TF applied to the max at the end.
- Depth: derived from entry/exit ze at the resolved hit; else opaque uses exit depth, transparent uses far (1.0).
- Binding: src/atlas/z3dimgraycasterrenderer.cpp:1486, 1626

Full‑Resolution Progressive Raycaster (paged bricks)

- Marches a ray using per‑block paging; reads from the atlas (`image_cache`) when mapped; yields partial progress when encountering UNMAPPED data.
  - src/atlas/Resources/shader/image3d_raycaster.frag:1
- Inputs
  - Entry/exit: `ray_entry_exit_tex_coord` (layer 0/1).
  - The previous round supplies `last_color` (partial color or packed peak) and `last_ray_depth`
    (next sample position and hit position, or the completion marker and resolved depth).
  - Paging: `page_directory`, `page_table_cache`, `page_directory_bases[level]`, `page_table_block_size`, `image_dimensions[level]`, `image_block_size`, `image_cache`, `image_address_to_normalized_texture_coord`.
  - LOD: `voxel_world_sizes[level]`, `ze_to_screen_pixel_voxel_size` to choose a level matching the pixel footprint.
  - TF: `transfer_function` for the active channel, `sampling_rate`, optional `iso_value` and `local_MIP_threshold`.
- Algorithm
  - Initialize from previous pass; if first pass, `rayDepth = -1` (unresolved).
  - Choose pyramid level via desired voxel size along the ray.
  - Divide one by the sampling rate times the largest component of `abs(rayVector * dimensions)`.
    Discovery, empty-space traversal and sampling share `atlasNextRaySample`. When the longest
    source axis times the sampling rate is below 2²³, the shader uses plain addition. This leaves
    a full FP32 spacing at the exit. Otherwise, if addition stalls, advance to the next larger
    float. Preserve every sum that already advances.
  - Keep the nested 255 × 255 traversal limit. After 255 samples, the draw may still be inside
    the same brick. Continue at the selected level in that case, including when compositing visible
    zeros. Discovery advances to the next brick without this pause. In the experimental per-sample
    mode, both passes also stop at a level crossing. Progress at each step does not guarantee
    completion within the traversal budget.
  - For non‑terminal levels: per‑block traversal
    - Compute `voxelCoord` and `pageTableCoord = voxelCoord / image_block_size`.
    - Fetch page directory at `page_directory_bases[level] + pageTableCoord / page_table_block_size`.
    - If mapped: fetch page table entry; if mapped and not empty, sample within that brick until leaving the block:
      - Subtract the logical brick origin from the clamped voxel. Check both bounds before using the unsigned local offset.
      - `paged_image_sample.glslinc` computes the fractional position before adding the physical slot and two-voxel halo.
        At the upper image face the fraction can equal one. `Z3DPagedInterpolation` applies the same rule
        to volumes and slices on every driver. With **High-precision paged interpolation** enabled or any
        physical cache edge above 2048 texels, interpolate eight texel reads using logical weights.
        Otherwise, snap the fraction to 1/8192 of a voxel if all three cache edges are powers of two,
        or to 1/256 for any other shape. Both grids use one linear lookup at LOD zero.
        OpenGL selects a cached program and Vulkan specializes its fragment stage for hardware or explicit
        interpolation. Both hardware grids use the same program or pipeline with a uniform grid size.
        Changing the per-image setting restarts refinement while retaining the physical cache and page mappings.
      - Composite (DVR/ISO/XRAY/MIP) with alpha scaled by 1/sampling_rate; advance `currentRayLength` by step.
    - If UNMAPPED: set `hitMissedBlock = true` to end the pass for CPU upload.
    - If EMPTY: skip ahead to the next block boundary.
  - Terminal level: sample monolithic `volume` directly with the same compositing logic.
  - Finish
    - For a missing page with rounds remaining, save `FragData1 = (currentRayLength, rayDepth, 0, 1)` to resume.
      For MIP and Local MIP, `FragData0` stores the four bytes of the peak intensity's float representation,
      one per normalized channel. Other modes save partial color. The next pass reads this state with `texelFetch`.
    - On the final allowed round, treat a missing page as the end of the ray.
    - Completed rays write premultiplied color to `FragData0` and
      `(atlasCompletedRay, resolvedDepth, 0, 1)` to `FragData1`.
- Binding & rounds: src/atlas/z3dimgraycasterrenderer.cpp:1337, 1352, 1371, 1381, 1392, 1416

Block‑ID Discovery (raycaster path)

- Each ray can request up to 32 logical block IDs. Only raster discovery needs an attachment for each group of four.
- Traversal mirrors the progressive ray LOD/step logic; collects IDs when page directory/table is UNMAPPED or MAPPED‑but‑needed; skips EMPTY.
- Binding & readback: src/atlas/z3dimgraycasterrenderer.cpp:1277, 1303

Slice From 3D (paged)

- Both mapped slice paths use the same paged sampler as the raycaster. Empty bricks contribute zero intensity,
  while missing bricks retain the resident preview.
- Transfer‑function slice: page lookup per pixel → sample cache → TF.
  - src/atlas/Resources/shader/image3d_slice_with_transfun.frag:1
- Colormap slice: same page lookup, then Nx1 2D colormap.
  - src/atlas/Resources/shader/image3d_slice_with_colormap.frag:1
- Inputs: page directory/table/cache, `image_dimensions`, `image_block_size`, `image_address_to_normalized_texture_coord`, `voxel_world_sizes`, `ze_to_screen_pixel_voxel_size`, and TF/colormap.
- LOD: chosen from eye‑space pixel footprint (`eyeCoord.z * ze_to_screen_pixel_voxel_size`). Terminal level samples the monolithic `volume`.
- Block‑ID variant writes the linearized block ID on UNMAPPED or mapped‑but‑needed.
  - src/atlas/Resources/shader/image3d_slice_with_transfun_blockID.frag:1
- Binding (GL): src/atlas/z3dimgslicerenderer.cpp:313, 335, 350, 402

2D Image Paths

- 2D + TF: sample red from `sampler2D` then TF; premultiply; optionally force opaque.
  - src/atlas/Resources/shader/image2d_with_transfun_single_channel.frag:1
- 2D + colormap: sample red then Nx1 2D LUT; premultiply.
  - src/atlas/Resources/shader/image2d_with_colormap_single_channel.frag:1

Layer Array Compositor (merge multi‑channel)

- Merges per‑channel color/depth layers into a single output using premultiplied alpha. Supports MAX_PROJ_MERGE for MIP.
  - src/atlas/Resources/shader/image2d_array_compositor.frag:1
- Usage: after drawing each channel slice/raycast into a layer array RT, sort/merge or max‑merge.
  - src/atlas/z3dimgraycasterrenderer.cpp:1579, 1664; src/atlas/z3dimgslicerenderer.cpp:369, 457

Two‑Input Compositor (mix two streams)

- Combines two color+depth textures with depth‑test or “first/second on top”, including a MIP‑friendly depth‑test with premultiplied blending.
  - src/atlas/Resources/shader/compositor.frag:1

Copy Completed Rays (progressive finalize)

- Copy only completed pixels and write their resolved depth to `gl_FragDepth`. A ray waiting for
  the brick at the exit face must stay hidden until it resumes or reaches the round limit.
  - src/atlas/Resources/shader/copy_raycaster_image.frag:1

Paging Data Structures (GL)

- Page Directory (`usampler3D RGBA32UI`): tiles of page‑table blocks; `.w` UNMAPPED/EMPTY; `.xyz` base of page‑table block.
- Page Table Cache (`usampler3D RGBA32UI`): per‑brick entries; `.w` state; `.xyz` base in `image_cache`.
- Image Cache (`sampler3D`): brick atlas of scalar voxels; normalized by `image_address_to_normalized_texture_coord`; padded (+2.0) to avoid seams.
- Level metadata: `image_dimensions[level]`, `image_block_size`, `voxel_world_sizes[level]`, `page_table_block_size`, `page_directory_bases[level]`, `pos_to_block_ids[level]`.
- CPU uploads between progressive rounds update these textures.
  - C++: src/atlas/z3dimg.cpp:1; bindings in renderers: src/atlas/z3dimgraycasterrenderer.cpp:1337, 1371; src/atlas/z3dimgslicerenderer.cpp:313

Numerical Details and Invariants

- Step size stability: DVR alpha scaled by 1/sampling_rate to keep integration stable across sample counts.
- LOD choice: per‑fragment level by on‑screen voxel footprint to minimize overdraw while preserving detail.
- Early exit: terminate on alpha saturation (DVR), threshold (LOCAL_MIP), or UNMAPPED (progressive resume).
- Depth resolution: interpolate between entry/exit ze at first hit; otherwise opaque uses exit depth, transparent uses far.
- Premultiplication: all color outputs premultiply rgb by alpha; compositors assume this.
- Safety: clamp voxel coords at brick edges; skip EMPTY regions; treat UNMAPPED as “request and resume later”.

Maximum Addressable Image Size

This section derives the theoretical upper bound on volume dimensions that the paging system can address, independent of GPU RAM, using the concrete parameters in code.

- Fixed parameters (GL path)
  - Page‑table block size: `m_pageTableBlockSize = (32,32,32)` (src/atlas/z3dimg.h:317)
  - Brick padding: `m_imageBlockSizePad = (4,4,4)` → 2‑voxel border each side (src/atlas/z3dimg.h:320)
  - Configurable brick nominal edge: `--atlas_image_block_size ∈ {64,128,256,512}`; effective interior brick size is
    `B = (--atlas_image_block_size) − 4` (src/atlas/z3dimg.cpp:47, 68)
    - The flag is a starting size. Atlas preserves the requested size when it fits; if the exact paging layout exceeds
      the 32-bit block-ID domain, it retries larger supported sizes in order (`128`, `256`, `512`) before failing.
  - Max 3D texture side used for page‑directory: `Z3DGpuInfo::max3DTextureSize() = min(2048, GL_MAX_3D_TEXTURE_SIZE)`
    (src/atlas/z3dgpuinfo.h:82, src/atlas/z3dgpuinfo.cpp:274)
  - `Z3DPagingCacheBudget::pageTableGrid` limits the page table to 512 texels per axis.
  - `Z3DPagingCacheBudget::imageGrid` limits the image cache to 2,048 texels per axis.
  - Block‑ID space: 32‑bit unsigned across all levels (shaders/CPU use `uint32_t`) (src/atlas/Resources/shader/image3d_raycaster_blockID.frag:1, src/atlas/z3dimg.cpp:575)

Two independent constraints bound the maximum image size D (voxels per axis, assuming cubic/isotropic for clarity):

1) Page‑Directory Texture Bounds (addressability per level)
- Level‑0 page‑directory dims per axis are: `PD0 = ceil( ceil(D / B) / 32 )`.
- Levels are packed across axes (src/atlas/z3dimg.cpp:342–364). For isotropic data the largest axis becomes roughly `PD0 + PD1 ≈ PD0 + PD0/2 = 1.5·PD0` after packing all levels.
- To fit within the 3D texture side limit `T = 2048`, require `1.5·PD0 ≤ T` → `PD0 ≤ floor(T/1.5) = 1365`.
- Therefore, `D_PD_max = B · 32 · 1365`.
  - With default `--atlas_image_block_size=64` → `B=60` → `D_PD_max = 60 · 32 · 1365 = 2,620,800` voxels per axis.

2) 32‑bit Block‑ID Space (global across all levels)
- Number of bricks at level l: approximately `(D / (B·2^l))^3`. Total bricks across all levels sum geometrically:
  `N_total ≈ (D/B)^3 · (1 + 1/8 + 1/64 + …) = (D/B)^3 · (8/7)`.
- Shaders/CPU encode block IDs as 32‑bit unsigned, so require `N_total ≤ 2^32 − 1`.
- Solving for D: `D_ID_max ≈ B · cbrt(((2^32 − 1) · 7)/8)`.
  - The constant `c = cbrt(((2^32 − 1) · 7)/8) ≈ 1,554.733553`.
  - With `B=60` → `D_ID_max ≈ 60 · 1,554.733553 ≈ 93,284` voxels per axis.
- The exact runtime check uses the actual rectangular dimensions and anisotropic LOD scales:
  `sum_l ceil(ceil(W/sx_l)/B) · ceil(ceil(H/sy_l)/B) · ceil(ceil(D/sz_l)/B) < 2^32 − 1`.
  For datasets with physical voxel sizes, `(sx_l,sy_l,sz_l)` may intentionally keep a coarse axis from downsampling for
  early levels, so the exact count can be much larger than the cubic estimate.

Which constraint dominates?
- For practical datasets, the 32‑bit Block‑ID limit is far tighter than the page‑directory texture limit. With default settings, the maximum addressable cubic volume is on the order of 93k³ voxels.

Results by block size (padding is always 4, so `B = block − 4`)
- `block=64  → B=60`:  `D_ID_max ≈ 93,284`, `D_PD_max = 2,620,800` → effective max ≈ 93k per axis.
- `block=128 → B=124`: `D_ID_max ≈ 192,787`,  `D_PD_max = 5,416,320` → effective max ≈ 193k per axis.
- `block=256 → B=252`: `D_ID_max ≈ 391,793`,  `D_PD_max = 11,007,360` → effective max ≈ 392k per axis.
- `block=512 → B=508`: `D_ID_max ≈ 789,805`,  `D_PD_max = 22,189,440` → effective max ≈ 790k per axis.

Notes
- These are theoretical addressability limits for the selected brick size. The per-device grids selected by `Z3DPagingCacheBudget` bound residency while paging refines sub-regions up to these limits.
- The page‑directory packing across axes ensures `~1.5×` overhead on the longest dimension for isotropic data; highly anisotropic data may shift which axis saturates first, but the 32‑bit Block‑ID bound remains the dominant constraint.
- Larger bricks reduce address pressure without dropping data. The trade-off is coarser paging granularity and larger per-brick uploads.

Derivation Sidebar — 1.5× Page‑Directory Packing

- For isotropic data, level‑l image dimensions shrink by ~2^l per axis. The per‑level page‑directory size is
  `PD_l = ceil( ceil(D / (B·2^l)) / 32 )` (src/atlas/z3dimg.cpp:338–342).
- We place page‑directory tiles for different pyramid levels along different axes (src/atlas/z3dimg.cpp:356–364):
  - l=0 at origin.
  - l=1 shifted along the second‑longest axis by `PD_0`.
  - l≥2 staged along the longest axis, each offset by the previous level’s extent along that axis (cumulative).
- Y‑axis extent: `PD_0 + PD_1 = PD_0 + PD_0/2 = 1.5·PD_0` dominates because later levels contribute less (`PD_2 = PD_0/4`, etc.) at the same Y offset.
- X‑axis extent: `max(PD_0, PD_1 + PD_2 + … + PD_L)` where the sum converges to `PD_0` (geometric 1/2 series). Thus X remains ≤ `PD_0`.
- Z‑axis extent remains ≤ `PD_0` as no inter‑level offset accumulates there in the packing scheme.
- Therefore the maximal per‑axis page‑directory side is ~`1.5·PD_0`, yielding `D_PD_max = B · 32 · floor(max3DTextureSize / 1.5)` with the GL cap checked at src/atlas/z3dimg.cpp:365–367.

Practical Tips

- Keep output sizes consistent across collaborating renderers to avoid churn.
- Release entry/exit leases when a progressive session ends (`renderImage` returns 1.0) to free pool capacity.
- Use `--v=1` to trace block‑ID discovery, upload timing, and round progression.

Glossary

- Entry/Exit Texture: 2‑layer 2D array (entry=layer 0, exit=layer 1) holding ray start/end positions
- Page Directory: Coarse mapping from image regions to page table cache locations; counts mapped bricks
- Page Table Cache: Fine mapping from brick logical coordinates to image cache atlas positions; supports “empty” flag
- Image Cache: 3D atlas of actual bricks stored in a GL texture
- Block‑ID Pass: Shader pass that encodes logical brick IDs per pixel to guide brick uploads
