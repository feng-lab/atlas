# Vulkan rendering roadmap

Atlas should show a useful preview quickly, refine every requested region and export a complete image even when the
volume exceeds device memory. Keep OpenGL as the reference for camera behavior, clipping, depth, picking and final color.

Track outstanding work in [one list](#outstanding-checks-by-trigger). The numbered sections record evidence.
Close each investigation with a decision and its measurements. Reopen it only for a reproducible failure,
a workload that changes the trade-off or a change to the implementation under test.
Prefer improvements shared by the interactive viewport and high-resolution capture.

## Current decisions

- **Backend and transparency.** Vulkan is the startup default with OpenGL fallback. Saved choices and
  explicit requests take precedence. Use PPLL for Vulkan performance comparisons and a common mode for
  cross-API checks. Keep ordered submissions and the existing DDP path. See [release checks](#release-checks).
- **Geometry and presentation.** SWC and static mesh culling, picking reuse after color edits and opaque
  geometry reuse during eligible volume refinements landed in `65a1d811`, `5378f6fa` and `b2756cb2`.
  Streamed meshes retain their LOD selection. Mixed previews coalesce during motion (`1634d9cd`).
  The Intel opaque-depth correction is in `9081cf3b`.
- **Volumes.** Keep adaptive resolution, independent DVR channels and separate paged caches. Resident
  packed channels support [component updates](#updating-a-single-resident-component). Compute discovery,
  partial page-table updates and [request reuse](#reusing-vulkan-compute-discovery-under-cache-pressure)
  are in production. Keep the existing request limit and refinement checkpoints.
  The traversal, single-channel DVR and color readback changes landed in `34d72975`.
  Keep the page format unchanged after the [transparent brick experiment](#transparent-regions-in-mapped-bricks).

## Outstanding checks by trigger

| Trigger | What remains to verify |
| --- | --- |
| MoltenVK update | Run a volume and slice with validation. Check the [integer-attachment diagnostic](#1-correctness). |
| Release or backend selection change | Run the [release checks](#release-checks), including startup and fallback on discrete and integrated GPUs. |
| Native Windows or Linux driver | Check shared and dedicated memory reporting during concurrent exports on lower-memory systems. Compare compute discovery time, ordered requests, restoration, padding and scratch use with raster under both budgets. |
| Distinct physical GPUs | Check shared host accounting, simultaneous tile workers and regional Qt paints during motion, cancellation and recovery. Include fractional scaling, monitor changes and picking. |
| Independent geometry driver | Compare coverage before color in `*WideMeshPreservesProjectedEdges`, `*MeshLodTileFragments` and `*PeelsTransformedSlopingMesh`. Check per-pixel PPLL store counts against reservations on Radeon and Intel. |
| Discrete GPU | Warm every frame slot. Isolate the PPLL offset change at fixed geometry. Measure count, store, sort and picking separately. Check packed component uploads with and without edits. |
| `drawIndirectCount` support | Compare direct and counted draws, buffer growth, odd peel limits and converged regions. |
| Extreme paged rays | The [bounded traversal](#3-bound-memory-and-feedback-bandwidth) can miss a remote peak. Before changing the limit, reproduce this on a real GPU and compare bounded continuation, cancellation and forward progress on both APIs. |

The December 31 Intel Mac handoff already covers the grouped quads and projected mesh captures.
The Radeon dense fragment store rose from 5.60 to 6.10 ms across eight commits. Those runs
cannot attribute the difference to the offset calculation alone. None of these platform checks
blocks the current backend choice.

See [image paging](Atlas_Image_Paging_and_Progressive_Rendering.md) for the rendering loop,
[multi-device rendering](VULKAN_MULTI_GPU_DESIGN.md) for tile ownership and the
[developer guide](DEVELOPER_GUIDE.md) for the frame and resource contracts.

## 1. Correctness

- [x] **Merge all volume and slice channels.** The Vulkan shader silently ignored layers
  after the sixteenth. The merge now uses the pipeline's layer count for both projection
  and depth sorting. On the M5 Pro, the last channel contributed to MIP, direct volume
  rendering and Z slices at 17, 24, 32 and 64 channels. All 30 comparisons with the previous
  shader at 2, 3, 4, 8, 15 and 16 channels matched, including overlapping layers at different
  depths. See `VolumeAndSliceMergeIncludeSeventeenthChannel`.
- [x] **Preserve block requests under collisions.** At `a4fc4c00`, a ninth distinct ID sharing the same eight probe
  positions could disappear before readback. The three parallel-flush shaders now share a full-cycle probe in
  `Resources/shader/vulkan/include/block_id_workgroup.glslinc`. A 16 × 16 group can contribute at most 1,024 IDs.
  The device test checks a full group and a partial group, duplicates, sentinels, per-attachment counts and the
  GPU-unique invalid-ID flag. All five methods returned the same sets on the reference volume at 1,280 × 960 and
  2,560 × 1,920. The converged PNGs at both sizes matched their pre-change references byte for byte on AMD. A paged
  Z slice also produced byte-identical images across all three parallel-flush methods on that adapter.
- [x] **Fit the paging cache to its owning device.** The Intel UHD Graphics 630 reported a large heap, a 2 GiB
  allocation limit and a 1.5 GiB budget. Its 8 GiB image cache produced a nearly black export with both the
  original and corrected shaders. `Z3DPagingCacheBudget` now selects the tier using the worker’s effective budget
  and limits both grids by its allocation ceiling. The default Intel cache is 256 MiB for images and 64 MiB for
  page tables on the reference scene. The volume PNG matched the previously capped Intel run byte for byte.
  A two-tile export used a 2 GiB R8 cache on AMD and a 256 MiB cache on Intel. Both the Intel and combined
  results were within one RGB level of AMD at 1,280 × 960. The AMD reference also matched with a half budget
  ratio and 256 MiB reserve. See `Z3DPagingCacheBudgetTest` for tier, grid and allocation boundary cases.
- [x] **Honor the volume round limit and surface read errors.** Finish each visible channel when its
  requests are satisfied or its last allowed draw resolves the samples collected so far. OpenGL and Vulkan
  use the same rule for interactive views and exports. Slices page independently of this limit.
  When a read fails after retries, keep the interactive result and warn in the status bar. Abort a capture
  before writing the affected frame. See [image paging](Atlas_Image_Paging_and_Progressive_Rendering.md).
  With the constrained cache below, both single-device and tiled two-device captures succeeded at one
  round. On AMD, the two-round and 100-round images matched byte for byte. On a long ray through two
  slabs, both backends preserved the dim front slab at one round and reached the brighter rear slab
  with more rounds. After an HTTP 500 on a preview or a full-resolution block, a Vulkan window could
  capture the healthy reference again in the same session. Single-process and two-worker animation
  exports preserved the existing video on read failure.
  Keep stereo, interactive cancellation during a page read, resize and retry, and forced page-table eviction
  in the release checks.
- [x] **Check the complete bindless layout on each adapter.** The default set requests 2,048 sampled images
  and three immutable samplers. Atlas uses the guaranteed set size or asks the logical device to approve the
  exact larger layout. With all other capacities at their defaults, `--atlas_vk_bindless_texture2d_capacity=569`
  fits exactly 1,212 descriptors on both reference GPUs. Requesting 570 previously triggered
  `VUID-vkCreateDescriptorSetLayout-support-09582`. Both devices now use 569 entries for that request, reserve
  2,424 descriptors across two slots and reproduce their reference PNGs without the validation error.
- [x] **Preserve slice depth across Vulkan passes.** With MoltenVK on the Intel UHD Graphics 630, the slice
  shader received the correct raster depth, but the copy pass sampled zero over most of the slice. Explicitly
  writing the raster depth in the dense and paged color shaders preserves visibility on both reference GPUs.
  For a 1,280 × 960 MIP Opaque volume and Z slice with Weighted Average, the count of pixels differing by more
  than ten RGB levels between AMD and Intel fell from 77,768 to four. The AMD reference was unchanged.
- [x] **Test image depth during Weighted Blended accumulation.** Both adapters previously produced just the
  slice in the mixed scene. The image shader now tests the sampled depth against opaque geometry. The merge
  composites surviving fragments over the opaque layer without reordering them by approximate depth.
  Vulkan OIT routes a volume and its slices to the same group, including when Stay On Top is enabled.
  The front and rear slab checks passed on both GPUs with Weighted Average, Weighted Blended, PPLL and
  Dual Depth Peeling. For both weighted methods, a two-worker export with 1,024-pixel tiles and a 32-pixel
  border matched the corresponding single-device tiled references at the join and differed by at most three
  RGB levels elsewhere.
- [x] **Check MIP sample selection across devices.** All four remaining pixels had nearly equal peaks on
  opposite sides of the slice within one paging round. At pixel (351, 340) the front peak was 47.201 on
  both GPUs. The rear peak was 47.160 on AMD and 47.217 on Intel. Each selected the brighter sample.
  Keep the strict comparison so an exact tie retains the frontmost peak and a brighter sample always wins.
  Tiling alone changed 12 pixels on AMD and 11 on Intel by more than ten levels, all inside the first tile.
  A diagnostic using the same full-frame rays for both layouts eliminated those large tiling differences on
  this scene. Hardware texture filtering and the rasterized entry and exit coordinates can still differ across devices.
- [x] **Separate axis placement from volume sampling in tiled exports.** Derive the axis square from the
  full image and crop its projection per tile. On the M5 Pro the first three 4K frames matched at all
  14,381 axis pixels with 1,024- and 2,048-pixel tiles. A separate test split the axes across four tiles
  on both APIs. Arrow and line colors differed from the direct render by at most one level.
- [x] **Measure full-frame analytic rays on Apple Silicon.** On the M5 Pro, rasterized entry and exit
  coordinates moved the first coarse sample from index 390 to 270 at (2902, 1039) when the same 4K view
  was tiled. Its intensity changed from 143 to 66. Analytic rays kept 143 across all three layouts.
  Direct and tiled images matched for seven compositing modes and a camera inside the volume on both
  APIs. A cropped view also exposed missing OpenGL global clip planes. Uploading the array by its base
  name reduced the cold fill from 404 to the expected 179 bricks. Regression tests move and clear the cut.
- [x] **Use analytic rays by default on every platform.** OpenGL and Vulkan share the same default and
  the `--atlas_volume_rendering_analytic_ray_setup=false` fallback. Analytic rays saved 253 MiB in the
  direct 4K test. On the final M5 Pro build, Vulkan GPU time changed from 505.6 to 507.5 ms
  (+2.7% in one order and −1.9% in the other). OpenGL render time fell from 526.1 to 520.7 ms.
  These are means of two run medians, each excluding the first of eight frames. All eight processes
  uploaded the same 5,726 bricks. The longer 1280 × 960 Vulkan comparison differed by +0.4%.
  On the 30 GiB volume, median camera-move latency to a ready preview fell 3.7–8.5% on Vulkan and
  2.3–4.8% on OpenGL across both execution orders. Resizing improved in both orders. Full refinement
  had no consistent winner. These measurements exclude window presentation.
- [x] **Check volume depth against opaque slices.** Orthographic views need linear eye depth and a
  constant pixel footprint. A two-peak test checks which side of a slice wins on both APIs, including
  tiny and reflected volumes. A boundary pixel checks that a preceding OpenGL slice cannot change
  volume filtering in the next draw. With a mesh, slice and volume together, repeated 320 × 240
  frames matched across direct and tiled exports in both projections on OpenGL and Vulkan.
- [x] **Keep hidden animation paths out of the initial camera bounds.** Including the camera glyph
  behind the eye shrank a test orthographic view to 0.257 voxels across. Excluding hidden, unselected
  paths also changes the clipping range of some perspective exports. In the 50-frame Vulkan 4K pan,
  34,770 of 414,720,000 pixels changed by more than one intensity level versus the previous analytic
  render. All 50 frames matched between direct and 1,024-pixel tiled exports with the corrected bounds.
- [x] **Stabilize slice depth across export layouts.** In the 960 × 720 green-slice view at Z = 84,
  OpenGL depth readback showed an unchanged volume depth and a changed slice depth at every one
  of the 938 pixels that switched layers with 512-pixel tiles. Of those, 932 retained the same
  displayed intensity. Evaluate slice depth in full-frame coordinates using the volume's projection
  coefficients. Keep the strict MIP comparison. The ordinary and transformed views previously had
  938 and 1 switches on OpenGL and 5 and 105 on Vulkan. Both now have zero on the M5 Pro across
  384-, 512- and 640-pixel tiles with borders of 0, 16 and 32 respectively. Differences in rasterized
  texture coordinates still change some output colors by one level.
- [x] **Align intensity slices and depth comparisons.** OpenGL and Vulkan use linear filtering for
  resident slices and previews. A native axis-aligned slice samples the selected layer at its center.
  Moving an oblique slice outside the image drops its previous output. Weighted image accumulation
  keeps the opaque layer on depth ties. Weighted Blended retains fragments that passed that test
  even when its approximate resolved depth falls behind the slice. Weighted Average uses the
  premultiplied image color once. A half-transparent red layer over a green slice now gives red
  128 on both APIs. Before correcting the Vulkan lighting buffer offsets, Weighted Blended gave
  near red and far blue equal weights. The two-layer test now gives red 163 and blue 28–29 on both
  APIs. Swapping the two depths reverses the dominant color.
- [x] **Check Vulkan host layouts against compiled shaders.** The original lighting block had the right
  total size but placed the second fog scalar at byte 72 instead of 68. Replaying that declaration
  triggered five compile-time checks. With those checks disabled, the independent reflection test
  caught the mismatch in all 33 shaders using the block. The M5 Pro run covered 129 uniform blocks
  and 61 push-constant blocks across 115 shader modules. Reinstating only the old Vulkan upload in a
  diagnostic build gave 96 for both layers instead of about 163 and 29. Squared exponential fog left
  red at 212 instead of the expected 64. Both Vulkan pixel tests failed without a validation error,
  while both OpenGL controls passed. All four passed with the corrected upload.
- [x] **Trace the remaining OpenGL and Vulkan differences in the 4K pan.** On the M5 Pro, both backends
  received identical ray matrices. At frame 38, pixel (2486, 1565), rounding during evaluation made
  Vulkan accept a grazing ray that missed the volume in a double-precision replay. Accumulating the
  pixel terms before the translation restored the background on both backends. At frame 39, pixel
  (1577, 812), reconstructing the box faces put sample 98 on opposite sides of voxel Z = 120.
  OpenGL entered a new brick one sample early and retained level 4 past the level 5 threshold.
  Using the exact limiting face coordinates made both backends switch at sample 99 and select
  sample 134. All 220 samples matched. The brick-entry resolution policy and strict MIP comparison
  are unchanged. Across 50 frames (414,720,000 pixels), differences above one RGB level fell from
  10,067 to zero. The maximum fell from 199 to 1. Alpha matched throughout.
  Direct and 1024-pixel tiled exports matched byte for byte in all 50 frames on each backend.
  Total reads and uploads stayed the same for each layout. One OpenGL upload moved to the preceding
  fill in the direct export. The resulting per-fill read and upload counts matched Vulkan.
  On the stationary first frame, Vulkan GPU time fell from 513.7 to 471.3 ms across two opposite
  execution orders. OpenGL frame time moved in opposite directions between orders.
  Replaying the December 19 sampling qualification with the archived Vulkan shaders reproduced all
  41 earlier images. Accumulating XY before translation reproduced all 41 later images, even without
  fused multiply-add. Pinning the faces alone left the earlier results intact. Of 787 changed pixels
  across 16 frames, 732 moved by one level and 55 switched layers at 11 distinct positions. All 11
  now agree with OpenGL. In the 73,728-ray checkerboard view, disagreements with an ideal camera
  went from 166 to 171 in normal mode and stayed at five in high precision.
- [x] **Test resolution changes within a brick independently of ray setup.** On 128,275 sampled volume
  hits, the first L3 index differed from a double-precision per-sample model on 90,581 rasterized rays
  at 2× sampling. Testing the projected footprint crossing reduced that to 165. Combining the crossing
  with the Vulkan loop exit reduced the 4K GPU median from 562 to 497 ms, close to the existing 498 ms
  in the same two-order test. The earlier switch can discard fine detail. It changed the visible layer at
  21,785 of 1,228,800 pixels in the Vulkan green-slice view, including 428 with unchanged intensity.
  Keep resolution selection at brick entry on all platforms. The per-sample model measures threshold
  timing. It does not measure preservation of fine structure or peak depth.
  Leave `--atlas_volume_rendering_sample_lod_transitions` off outside controlled comparisons.
- [x] **Preserve the MIP peak across paging rounds.** Saving a filtered peak of 100.25 in one normalized
  16-bit channel rounded it down. On resume, a second equal peak behind a dim slice incorrectly replaced
  the first. Vulkan and OpenGL now store the peak's four bytes in the existing accumulator until the ray
  finishes. With 64-texel blocks (two rounds) and 128-texel blocks (one round), the images matched pixel
  for pixel on both Vulkan devices and on AMD OpenGL. A brighter rear peak still won in both layouts.
- [x] **Verify converted page identity.** After changing a 16-bit gradient's display range from 0–65,535
  to 0–32,768, all 76,800 pixels in both the slice and volume retained the old intensities on AMD and Intel.
  The host copy in `ZVulkanResidencyManager` bypassed the range-aware source cache. Reuse now requires a
  matching display range, level sampling scale and padded extent for the same image, channel and block.
  On both GPUs, the slice and volume matched fresh renders pixel for pixel after the edit, after panning to
  unseen blocks and after returning. GPU readback also matched after slot eviction, backing reclamation and
  a change in the source sampling scale at level 1.
- [x] **Bound dynamic PageData descriptors to their shader layout.** On the Apple M5 Pro, a 256 KiB
  descriptor covered the entire uniform arena. Any nonzero dynamic offset then exceeded the buffer.
  Each frame slot now prepares a descriptor for each required level count before recording. The four-level
  equal-peak MIP test uses 320 bytes and checks for `VUID-vkCmdBindDescriptorSets-pDescriptorSets-01979`
  alongside its pixel assertion. With validation enabled on M5 Pro, the reported count fell from six to zero.
  See `VulkanImgPageDataTest` for the case where a smaller allocation ends exactly at the arena boundary.
- [x] **Respect scratch lease and image pack lifetimes.** During backend switches, `Z3DRendererBase`
  can release scratch targets through borrowed lease addresses. At teardown, each lease returns its
  own slot on destruction. When replacing an image, `Z3DImgFilter::setData()` disconnects its three
  connections to the old pack and preserves unrelated subscriptions.
- [x] **End scene loading when the 3D view cannot start.** Verified that closing the view or its owner
  ends startup, a failed view can reopen, and a successful Vulkan-to-OpenGL fallback restores the scene.
- [x] **Identify the integer-attachment diagnostic.** Atlas disables blending on both
  block-ID pipelines. The [SDK 1.4.363.1 driver](https://github.com/KhronosGroup/MoltenVK/blob/db66022459ffb663aa2b50f6b018bc2e124f5edf/MoltenVK/MoltenVK/GPUObjects/MVKPipeline.mm#L1835-L1836)
  warns for non-blendable formats even with blending disabled. [Upstream](https://github.com/KhronosGroup/MoltenVK/blob/main/MoltenVK/MoltenVK/GPUObjects/MVKPipeline.mm#L1807-L1808)
  checks the attachment's blend enable flag.

### Reproducing the paging failures

With a Release build and a configured Vulkan ICD, run the GPU regression from the repository root. Repeat for each
adapter using `--atlas_vk_device_index=N`. The original shaders returned only 16 of 1,040 expected IDs across the
two groups on both a Radeon Pro 5600M and an Intel UHD Graphics 630. The corrected shaders returned all 1,040.

```sh
ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 build/Release/zvulkantileworkerpooltest \
  --gtest_filter='ZVulkanBlockIdCompactionTest.*'
```

To check mixed image depth, set `GPU` to the Vulkan adapter index and repeat the following test on each device.
The test places bright slabs in front of and behind a dim opaque slice. Weighted Average and Weighted Blended
must show the front slab and hide the rear slab with Stay On Top both off and on.

```sh
ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 build/Release/zvulkantileworkerpooltest \
  --gtest_filter='ZVulkanImageDepthTest.*' --atlas_vk_device_index="$GPU"
```

The paging tests compare R8 bricks with a fresh conversion after display-range and sampling changes,
slot eviction and cache reclamation. They also place equal peaks on either side of a dim X slice. The
front peak must remain visible when the ray reaches the rear peak in a later paging round. The camera-return
test compares captures after eviction from an eight-slot cache and with reversed load order in a 5 × 3 × 1
cache. Each comparison uses a fixed layout and must reproduce the original A image exactly.

```sh
ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 build/Release/zvulkantileworkerpooltest \
  --gtest_filter='ZVulkanImagePagingTest.*' --atlas_vk_device_index="$GPU"
```

To test cache sizing, use a paged volume with a known nonempty result. Set `SCENE` to the scene path and
`GPU` to the adapter index. Run with default budgets, then add `--extra-arg=--atlas_vk_residency_budget_bytes=1761607680`
for a constrained reference. Compare the reported grid, preview scale, allocation diagnostics and decoded pixels.
Repeat with a slice alone and with both the volume and slice visible.

```sh
python3 util/benchmark/export_scene_animation_stability.py \
  --backend vulkan --scene "$SCENE" --scene-runs 1 \
  --scene-width 1280 --scene-height 960 --output-root "$(mktemp -d)/result" \
  --vulkan-perf-mode light --extra-arg=--v=1 --extra-arg=--atlas_vk_device_index="$GPU"
```

To test the round limit, use a paged scene that needs two rounds at the selected budget. With `testscene6.scene`
at 2,560 × 1,920 and 1,680 MiB on AMD, the first tile needed 1,672 blocks for 1,024 cache slots. Confirm the
pressure condition in the paging log on other devices. All three exports should succeed. On the reference
device, the one-round export should warn once and the two-round and 100-round exports should finish
without a round-limit warning. Compare the latter two PNGs byte for byte.

Separately, make a required network block unavailable after the preview loads. Check that the interactive view
keeps drawing, the export exits with an error and an existing output survives. Restore the block and retry.

```sh
out=$(mktemp -d)
for rounds in 100 2 1
do
  python3 util/benchmark/export_scene_animation_stability.py \
    --backend vulkan --scene "$SCENE" --scene-runs 1 \
    --scene-width 2560 --scene-height 1920 --output-root "$out/round-$rounds" \
    --vulkan-perf-mode light --extra-arg=--v=1 \
    --extra-arg=--atlas_log_3d_paging_frame_stats=true \
    --extra-arg=--atlas_vk_residency_budget_bytes=1761607680 \
    --extra-arg=--atlas_volume_rendering_maximum_round="$rounds"
done
```

For a separate compaction check, add `--extra-arg=--atlas_benchmark_vk_blockid_compaction=true`. Atlas compares
the five methods on the same attachments. Disable this check for timing runs because it adds GPU work and readback.

## 2. Measure and batch page uploads

- [x] **Measure the whole paging interval.** With `--atlas_perf_mode=light` or `full`, compare `VK paging`
  lines by frame, channel, round and page-cache generation. They report demand, processed pages, mapped and
  empty pages, converted host hits, source requests, failures after retries, committed bricks and transfer totals.
  A source request may hit the region cache or share network chunks with other bricks. Inspect HTTP diagnostics
  for individual transport attempts. Fence wait time is included in elapsed time.
- [x] **Batch ready bricks.** `ZVulkanPagedImageBlockUploader` preserves the shadow-first order and assigns
  cache slots to the ready prefix in request order. `ZVulkanTexture` copies disjoint regions with one staging
  map, transition pair and wait per group. A repeated slot or the staging target starts a new group. The full
  directory and changed page-table entries follow the content. Unchanged metadata costs no transfers.
- [x] **Group consecutive R8 uploads along X.** On the M5 Pro, 32 adjacent 64³ bricks took
  1.15 ms separately, 0.70 ms packed by row and 0.49 ms with the common row width known at compile
  time. Reversed destinations stayed separate. The original grouping patch helped the Radeon but
  slowed this transfer on UHD 630. Retest the shorter row copies there. Across 50 4K frames, M5 Pro
  copy regions fell from 14,994 to 1,684 with identical frames, transfer bytes and waits.
- [x] **Group neighboring transfers after slot assignment.** Sort only disjoint copy
  descriptors within a submission. Keep request order, slot replacement and the barrier
  between repeated writes to one slot. On the M5 Pro at 2,048 MiB, 11 warm 4K camera
  moves across the 30 GiB volume needed 3,863 copy regions instead of 19,954. Median
  refinement fell from 193.7 to 163.6 ms and from 190.8 to 162.5 ms in opposite orders.
  At 1,680 MiB the region count stayed at 3,704 and timings were similar. All 96 preview
  and full-resolution comparisons matched. Upload bytes and waits were unchanged.
- [x] **Overlap brick packing with the preceding transfer.** Reuse disjoint space in the
  existing staging buffer when available. On the M5 Pro, after grouping transfers, the
  mean of two opposite-order run medians for 11 warm 4K moves across the 30 GiB volume
  fell from 199.3 to 163.9 ms at 2,048 MiB and 236.0 to 201.0 ms at 1,680 MiB. These
  times include preview and refinement through offscreen readback. Preview alone,
  automatic residency and the mixed scene changed little. All 240 preview and refined
  frames matched, as did staging sizes and 390 paging records excluding timings.
  At 1,680 MiB, two opposite-order pairs of 50-frame 4K exports averaged 14.19 → 13.92 s
  in rendering. Both pairs matched every frame and paging record. In the mixed scene at
  2,048 MiB, two 12 MiB batches fit in 24.75 MiB of staging, saving about 3 ms per move
  but increasing waits from 264 to 330. Keep the 16 MiB target.
- [x] **Overlap reads and transfers within a fill.** The existing parallel readers continue on the CPU executor
  while the rendering lane transfers completed groups. The lane joins the reader before leaving the fill.
  `ZVulkanImagePagingTest.BatchesPreserveBrickOrderAcrossEmptyPagesAndEviction` checks GPU bytes, empty pages,
  eviction and a pan back. It cancels with one completed batch and one pending brick, checks the next metadata
  refresh and retries with a mixed host/source batch. A local HTTP 500 on a fine chunk preserved existing volume
  and slice exports. Both succeeded after recovery. In a wider view, 28 bricks committed and the eight failed
  bricks remained unmapped. The capture still stopped before replacing the output.
- [x] **Overlap small local reads with host restores.** Upload the first host batch before
  a reader can cancel the fill. Start at most one batch of source reads alongside later
  full host batches. On the M5 Pro at 1,680 MiB, 106 of 454 fills qualified. Those fills
  saved 0.26–0.28 s per warm 50-frame 4K export. Across four pairs, all 200 frames and
  1,816 paging records matched. A separate probe passed 96 cancellation and retry checks,
  including forcing the reader to finish before the second batch. The Release application
  matched the baseline with both capped and automatic residency. Automatic residency
  needed no restores. Keep the existing schedule for Neuroglancer and larger read sets.
- [x] **Reduce work per new brick.** Both backends need only the source maximum to classify a block.
  Scan integer values in the existing brick worker and keep the floating-point reduction unchanged.
  On the M5 Pro, two opposite-order pairs of 50-frame 4K Vulkan exports averaged 3.13 → 2.71 s
  in paging and 14.70 → 14.27 s rendering. All 200 frames and 1,336 paging records matched the
  reference, excluding timings. Median time to full detail on movements requiring reads went from
  56.9 to 53.3 ms on OpenGL and 44.6 to 42.9 ms on Vulkan. Resident frames changed little.
- [x] **Measure padded brick resizing and interrupted fills.** Skip unused source planes, avoid
  resampling unchanged integer XY planes and retain page-table changes across cancelled fills.
  For the nine views requiring reads in a 48-move M5 Pro traversal, median time to full detail
  fell from about 43 to 29 ms on Vulkan and 59 to 40 ms on OpenGL. Resident views and the
  number of source reads were stable. The complete traversals measure resizing, while the
  cancellation tests check deferred uploads and full recovery after a generation gap.
- [x] **Measure empty output planes in padded bricks.** Skip clearing and converting an accumulator
  when all contributing integer planes are blank. On the M5 Pro, a single-thread cubic resize of a 64 × 64 × 2048
  R8 brick to 64³ with 169 populated planes took 0.97 → 0.76 ms. Fully populated input took
  6.29 → 6.18 ms. Four alternating pairs reproduced every output byte across integer and float inputs.

### Upload comparison

Use the same paged slice at 1,280 × 960, `--atlas_image_block_size=64`, `--atlas_perf_mode=light`,
`--v=0` and `--atlas_debug_vulkan=false`. Run validation separately for correctness.
Alternate `--atlas_vk_paging_upload_batch_bytes=262144` (one brick) and the default 16 MiB. Three runs per setting
on each adapter produced these medians for the first fill. All outputs matched the corresponding pre-batching PNG
byte for byte. These timings cover paging only.

| MoltenVK adapter | One brick, wait | Batched, wait | One brick, elapsed | Batched, elapsed |
| --- | ---: | ---: | ---: | ---: |
| Radeon Pro 5600M | 242.2 ms | 211.9 ms | 551.1 ms | 534.5 ms |
| Intel UHD Graphics 630 | 86.3 ms | 27.2 ms | 372.3 ms | 311.5 ms |

Of 432 requests, 53 were empty. The 379 remaining bricks fit into six transfers. Including both metadata
textures, this reduced waits from 381 to 8. Both paths copied the same 381 regions and byte count per adapter.
The next pass used the existing mappings with zero uploads. At 2,560 × 1,920 with a 1,680 MiB budget, each
adapter committed 2,039 bricks across five fills, including 464 host restores, with 43 waits. The PNGs still
matched the pre-batching references. Track full metadata cost separately when evaluating memory and feedback
changes.

## 3. Bound memory and feedback bandwidth

- [x] Separate brick, directory and page-table transfers with `--atlas_vk_log_paging_memory`. Count shared
  image payloads once across one device's shadows and the process-wide image-region cache. Record device
  residency, scratch and staging alongside the existing per-fill counters. Measure timing separately with
  memory collection disabled.
- [x] Measure multi-channel paging through region and source tile cache evictions. On the M5 Pro
  with a 1,680 MiB budget, a two-channel volume used 128.52 MiB of GPU page metadata. Deferring
  allocation saved 64.26 MiB only until the second channel was used. With both channels visible on
  opening, hiding one, panning and showing it again produced the same allocations and paging records
  in both implementations. Keep eager metadata allocation and acquire the R8 brick cache on demand.
  - Four disjoint views followed by a return to the first produced identical frames under the restricted
    and automatic budgets. With the restricted budget and smaller host caches, the region cache held
    97.5 MiB but the device still referenced 1,436.5 MiB of converted host bricks, including that overlap.
    Each channel restored 807 bricks on return without a source tile read. Under the automatic budget,
    those bricks stayed mapped. The two-channel fixture linked two NIM sources through HDF5 and was
    used for memory and correctness measurements only.
  - The restricted layout held 1,024 slots per channel at 256 KiB per brick. Even if the 512 MiB of
    logical slot contents and 97.5 MiB of regions were disjoint, at least 827 MiB of the converted
    bricks lay outside both sets. The shorter A → B → A pan restored 621 bricks per channel, or
    310.5 MiB total. Preserve that short-pan benefit when testing smaller retention budgets.
- [x] Test shorter retention of displaced R8 bricks on a local single-channel NIM volume. The M5 Pro
  used a 1,680 MiB GPU budget, 1,024 slots and 256 KiB bricks. A temporary build kept every occupied
  slot's recovery copy. After completed uploads it released the oldest displaced copies by upload
  or restore time. Two trials in opposite orders measured the last paging fill with validation and
  memory snapshots off. The MiB values below come from separate snapshots of the region cache and
  Vulkan host copies, counting shared payloads once.

  | Displaced copies per channel | Region cache | Short return (ms) | Four-view return (ms) | Four-view max sampled MiB |
  |---|---|---:|---:|---:|
  | Current policy | 97.5 MiB | 24.5 / 25.6 | 37.4 / 31.7 | 718.25 |
  | None | 97.5 MiB | 163.4 / 180.3 | 375.3 / 431.1 | 256 |
  | Up to 160 MiB | 97.5 MiB | 24.6 / 25.0 | 388.8 / 406.7 | 416 |
  | None | Default (30% of RAM) | 24.8 / 24.7 | 31.6 / 32.1 | 718.25 |

  A 160 MiB allowance covered the 621 short-pan restores. After three intervening views, even a
  256 MiB allowance missed all 807 returning bricks. With the default region cache, the same 807
  requests hit memory and dropping the extra references freed no payloads. All completed images
  matched their unrestricted counterparts. The source tile cache used 6% of RAM, with region disk
  caching disabled. Cache misses can still hit the operating system's file cache.

  Both experimental 4K exports matched all 50 reference frames at the default 1,080-pixel tile size
  and normal host cache settings. Retaining 160 MiB of displaced copies gave 33,577 direct restores
  and 8,747 region memory hits. With none retained, the region cache served 42,310 requests. Each
  export still assembled 15,902 bricks from the source, including empty results. The order of host
  restores and reads affected slot reuse, so upload counts varied slightly. Treat these runs as
  correctness checks because they overlapped other work.
- [x] **Measure sustained paging on unified memory.** The 48 GiB M5 Pro reported a 37.44 GiB Metal
  recommended working set and the same automatic MoltenVK budget. A single-channel 30 GiB local
  NIM pan reached a system memory warning with only 8.71 GiB of tracked device residency. The
  run stopped at the first warning. All 19 completed PNGs matched both Vulkan controls.
  System pressure depends on other applications as well as Atlas.

  At 1,280 × 960, visit 19 positions in alternating rows, retrace them, then repeat the first,
  last and first views. Start at (4,800, 6,550, 84) with the eye 1,600 units back along −Z,
  a 45° field of view and a negative Y up vector. Step 1,700 in X, reversing direction after
  every ten views and increasing Y by 1,292. Use full-resolution opaque MIP with a sampling
  rate of 2, 64³ padded bricks, fresh disk caches and one worker. The 8 GiB R8
  grid occupied 8.25 GiB including allocation padding. The following are sampled peaks in GiB.
  Process footprint comes from macOS `ri_phys_footprint`. The other columns describe payloads
  within the application and must not be added to that footprint.

  | Vulkan configuration | Decoded tiles | Distinct converted bricks | Tracked device | Process | Completed frames |
  |---|---:|---:|---:|---:|---:|
  | Defaults | 8.49 | 8.99 | 8.71 | 28.57 | 19/41, stopped |
  | Only source tile ceiling reduced to 6% | 2.88 | 8.99 | 8.71 | 22.45 | 41/41 |
  | Only strict device budget set to 12 GiB | 8.49 | 8.99 | 4.59 | 23.99 | 41/41 |

  A shorter 13-position control kept 6.33 GiB of converted bricks whether the region ceiling
  was 30% or 6%. Vulkan still owned the 3.45 GiB removed from the region cache. The two runs
  peaked at 23.87 and 23.77 GiB respectively. Neither region nor tile eviction counts alone
  measure released RAM.

  For timings, disable memory snapshots and validation. Compare strict 20 and 12 GiB device
  budgets in both orders. Match the R8 allocation plus decoded tile allowance at 11.13 GiB.
  Set tile/region proportions to 0.06/0.30 and 0.1459375/0.2140625 respectively so both
  configurations allow up to 1,400 read tasks per batch and the 8.99 GiB of converted data
  fits either region ceiling. All 164 PNGs matched. Times sum per-frame rendering pipeline evaluations
  in seconds, excluding PNG writes. The return includes the three extra visits.

  | R8 grid | Outbound, runs 1 / 2 | Return, runs 1 / 2 | Return restores | Return transfer |
  |---|---:|---:|---:|---:|
  | 8 GiB | 17.00 / 13.94 | 1.72 / 1.69 | 6,081 | 1.91 GiB |
  | 4 GiB | 14.06 / 13.55 | 2.59 / 2.60 | 23,201 | 6.93 GiB |

  The larger grid helped on return. The smaller grid left more room for source reuse and
  required fewer tile reads on the outbound pass. End-to-end times changed order between runs.

  Two 50-frame 4K Vulkan exports at the default tile size each matched all reference PNGs.
  They committed 14,111 bricks each and peaked at 17.72 GiB with the defaults and 16.08 GiB
  with a 6% source ceiling. Source tile reads increased from 20,254 to 21,440. The wider image
  visited less distinct data than the pan. Both exports included memory snapshots.

  The OpenGL control used the first 12 positions, their reverse and three extra visits.
  All 27 frames matched across the three configurations. Process footprint peaked at
  20.65 GiB with defaults, 15.57 GiB with a 6% source ceiling and 17.04 GiB with a 4 GiB
  R8 grid. The smaller grid required 9,806 region memory hits on return, with no source
  tile reads. The other two runs kept the returning bricks mapped.
- [x] **Measure the cost of releasing displaced Vulkan copies after region eviction.** Extend the
  pan to 35 positions with an 8 GiB strict budget (2 GiB R8), 6% source tiles, the default
  30% region ceiling and disk caching enabled. The region cache evicted 7,633 bricks, yet
  Vulkan retained 16.26 GiB in total and restored all 63,857 returning requests directly.
  Repeating the run with the experimental build that releases displaced references reduced distinct converted
  data to 14.40 GiB. On return, 53,777 requests hit region memory, 6,272 hit the region disk
  cache and 3,808 required source assembly. All 73 images matched. This comparison used fixed
  limits. The pressure tests below use default host cache limits.
- [x] Release pack-specific decoded tiles on final close and failed open. Across 17 opens of
  the same NIM file (444,808 descriptors, 16 tiles touched per open), retained tile data fell
  from 68 MiB to zero. All 16 reopens reused the same assembled region. Median final close
  took 49.4 ms before and 54.9 ms after, one series each with a sparse working set.
- [x] **Compare a half-RAM process target with retaining useful tiles.** On the 48 GiB M5 Pro,
  the earlier 24 GiB target preserved the 41-frame pan on both APIs, a two-channel 15-frame
  sequence and a 50-frame Vulkan 4K export. Most returns reused converted bricks, masking
  the cost of evicting decoded tiles. Using a 16 GiB worker budget as physical RAM made
  this worse, increasing source tile reads by 21%.

  To force reassembly, visit the first 16 pan positions, change the display range from
  [0, 255] to [10, 226], revisit positions 1–5 and repeat 1, 5, 1. Compare the half-RAM
  prototype with the higher process threshold in opposite orders on Vulkan, with snapshots
  disabled. No pressure warnings or swap-outs occurred. All 24 PNGs matched in each run.

  | Execution order | Return tile reads, half / higher | Return render seconds, half / higher | Export wall seconds, half / higher |
  |---|---:|---:|---:|
  | Higher first | 13,460 / 0 | 4.90 / 4.03 | 28.15 / 29.89 |
  | Half first | 13,781 / 0 | 4.83 / 3.86 | 26.19 / 24.48 |

  Peak footprint rose from 25.39–26.19 to 29.06 GiB. The return pass benefited in both
  orders. Whole-export timings were inconclusive. A longer 19-position experiment with
  only the higher threshold stopped after 27 frames when system-wide swap-outs rose by
  514 MiB. The system counters cannot identify which process swapped.
- [x] **Use physical RAM and system pressure across backends.** Keep the existing cache ceilings
  and GPU grids. After file-backed read batches, [ZPagingMemory](../src/atlas/zpagingmemory.h)
  checks the process estimate and pressure independently to avoid double-counting shared pages.
  A system shortfall can trigger a trim even if the driver accounts for GPU pages elsewhere.
  Keep hot tiles across repeated warnings. Only decoded tiles can be released by this guard.

  On macOS the asynchronous warning prototype missed a pressure event during a 19-position
  changed-range run. System swap-outs rose by 146 MiB. The monitor stopped a two-channel
  run after five frames. The revised implementation queries the pressure level directly at
  each read-batch boundary when the OS exposes it.

  Both replays encountered system warnings and completed without observed swap-outs. The
  changed-range sequence matched all 29 images, peaking at 31.75 GiB. Five trims left
  3,635 repeat source tile reads versus 17,938 with the half-RAM target. The two-channel
  sequence matched all 15 images, peaked at 31.89 GiB and released 3.54 GiB of decoded
  tiles in one trim. It retained both GPU caches (16.5 GiB total) and required no source
  reads on return. These are single runs under varying system load.

  Below the pressure threshold the 24-frame OpenGL and Vulkan runs matched all images
  with no repeat tile reads. The 16 GiB worker matched 19 images with a read batch of 300
  instead of 800. The 4K Vulkan export matched 50 frames and committed 14,111 bricks.
  None of these runs trimmed tiles or recorded system swap-outs.
- [x] **Distinguish pressure at startup from pressure during a job.** A warning present
  at the first read batch could keep the decoded cache near the size of that batch.
  Under a simulated continuous warning, the 12-position display-range replay on the
  48 GiB M5 Pro retained 0.35 GiB and needed about 17,570 repeat tile reads. A small
  protected cache still needed 14,816. Allowing the process to grow up to the default
  host cache share retained 6.51 GiB and avoided all repeat reads. Timings varied.

  Applying that allowance to new warnings as well delayed relief. With a 4 GiB idle
  helper the monitor stopped the export after 20 frames as system swap-outs rose by
  283 MiB. Limit the allowance to a warning already active at startup. End it on
  recovery, critical pressure or reaching the host share. Later warnings act immediately.

  The 16-position replay then matched all 24 reference frames with both an idle and
  an active helper. The idle helper's resident set fell to 36 MiB. The active helper
  touched each page repeatedly and retained about 4 GiB. Both runs trimmed decoded
  tiles and recorded zero system swap-outs. Warning onset varied, so these runs check
  the response and cannot rank background workloads by cost.
- [x] **Keep displaced Vulkan bricks after decoded-tile trims.** Repeat the 35-position pan
  on the 48 GiB M5 Pro with default host caches. The first pressure warning preceded the
  first region eviction. At the turn, the region cache still shared 14.40 GiB of converted
  bricks with Vulkan. Only 1.86 GiB belonged exclusively to Vulkan.

  | Treatment during pressure, automatic GPU budget | Vulkan-only at turn (GiB) | Peak process (GiB) | Return region requests | Return render (s) |
  |---|---:|---:|---:|---:|
  | Keep displaced copies | 1.86 | 31.53 | 0 | 5.22 |
  | Compress uniquely held displaced copies with LZ4 | 1.30 | 31.87 | 0 | 6.39 |
  | Release uniquely held displaced copies | 0.05 | 31.51 | 7,916 | 7.72 |
  | Release all eligible displaced copies | 0.05 | 31.50 | 35,861 | 7.34 |

  These are single runs with memory snapshots. The three experimental variants had
  access to the local source. Selective release cost 7,112 region disk hits and 804 fresh
  assemblies. Releasing shared references saved no additional memory at the turn. Neither
  release policy guarantees recovery after losing the source. Compression avoided region
  requests, but its savings came too late to lower the peak.

  With snapshots disabled and displaced copies retained, automatic sizing restored 36,420
  bricks in 4.58 seconds of return rendering, compared with 63,857 in 6.78 seconds at an
  8 GiB GPU budget. Both avoided region requests on return. All seven runs matched the same
  73 PNGs and recorded no system swap-outs.
- [x] **Separate shared payloads from device allocations.** Two logical devices on one M5 Pro
  shared a converted brick through the region cache while retaining independent GPU allocations.
  Keep pinned, in-flight and sole recovery copies protected, including sources that can go offline.
- [x] Evaluate `--atlas_vk_partial_page_table` across discrete, integrated and Apple Silicon GPUs. The earlier
  experiment in `3187b19b` uploaded individual 32³ blocks. The shared ownership and generation checks from
  `83db2b28` let one fill publish smaller regions together. Interrupted fills can retain changes across
  consecutive generations. Eviction still requires a full copy. Keep the full directory copy.
  - With 1080-pixel tiles and a 64-pixel border, both orders of the 50-frame 4K export favored
    partial updates. Mean worker time fell from 51.75 to 40.86 seconds on Radeon Pro 5600M
    and from 19.77 to 18.85 seconds on M5 Pro with full profiling. All 200 frames per GPU
    matched their references. M5 Pro uploaded 3.70 GB instead of 34.96 GB across 276 publications.
    A second comparison on the final M5 Pro build with light profiling took 19.41 and
    18.29 seconds respectively. Across four series all 800 frames and 5,344 logical paging
    records matched. GPU time barely changed. One slow startup reversed the wall-time result
    in an earlier light series. Repeat the timing on UHD 630 and native Vulkan drivers.
  - Initial 1280 × 960 checks on the Radeon Pro 5600M and UHD 630 reduced the table write from
    108 MiB and 64 MiB respectively to 6,912 bytes each. Both retained eight waits and 379 brick uploads.
    With a 1,680 MiB budget at 2560 × 1920, four table writes fell from 256 MiB combined to 85,920 bytes.
    Initial texture creation and staging capacity still reflect the full table size.
  - In a 1280 × 960 A → B → A pan with 1,024 GPU slots, the two disjoint views used 825 and 820 bricks.
    The return retained 204 bricks and restored 621 from host memory. All 1,645 shadow payloads were shared
    with the region cache (411.25 MiB total). Each image matched its counterpart across upload modes.
  - In the earlier M5 Pro tests all 568 exports agreed between modes. The single-tile 4K animation
    needed only 45 publications. Table writes fell from 4,860 MiB to 1.99 MiB over 50 frames.
    Across four timed pairs the second run won in both orders. Aggregate
    render time fell 0.52% and wall time rose 0.15%. Peak allocations were unchanged.
- [x] Trace the separate A → B → A visibility change after slot reuse. At Radeon pixel (99, 667), all 86
  sample positions and their eight neighboring texels matched on return. Moving the brick changed one
  filtered value from 153.810 to 153.389. The 153.718 rear peak then won behind the slice, changing the
  pixel from 154 to 47. Computing the interpolation phase before slot translation preserves the front
  peak on both visits. See `paged_image_sample.glslinc` and the paging tests above.
  - With the original shaders the 1,024-slot pan changed 578 pixels on Radeon, 690 on Intel and 287 on
    M5 Pro. On Radeon and Intel the corrected shaders reproduced A byte for byte under automatic,
    constrained and over-capacity budgets with both upload modes. Those exports allowed preview
    samples when a slice exceeded capacity. See the later slice retry checks below.
- [x] Verify the Vulkan sampling correction on Apple Silicon. The M5 Pro reproduced the initial view after
  eviction and reversed discovery. Reusing the logical brick origin reduced the corrected MoltenVK draw
  batch from 8.139 to 4.504 ms on the 30 GiB volume with unchanged images.
- [x] Verify OpenGL camera return and reversed discovery on the Radeon Pro 5600M, UHD 630 and M5 Pro.
  On the M5 Pro, increasing the synthetic cache from 15 to 16 slots reduced median draw time from
  23.93 to 6.12 ms but changed the visible layer on 151 of 73,728 rays. Forcing explicit interpolation
  on the larger grid reproduced the smaller grid's images.
- [x] Check sampling accuracy independently of camera return. At recorded OpenGL sample positions,
  explicit interpolation agreed with the reference layer on all 73,728 rays per GPU. Filtered lookups
  disagreed on 139 Radeon, 149 Intel and 151 M5 rays. Readback changed some Intel pixels, so these
  counts describe the traced rays. Independent depth readback without shader edits confirmed 149 layer
  changes between the ordinary Intel layouts. Isolated Vulkan and OpenGL samplers agreed at identical
  inputs on both Intel Mac GPUs, including halo and upper-face cases.
  - On the 30 GiB pressure scene, the hardware path and the reference picked opposite sides of the
    slice on 2 Radeon and 10 Intel rays in a targeted set of 112. Changing only the OpenGL raycaster
    to explicit interpolation reproduced all 12 predicted switches without tracing. This set includes
    known close peaks and cannot estimate an image-wide error rate.
- [x] Evaluate direct 8-bit phase rounding for irregular R8 caches. Isolated OpenGL and MoltenVK
  samplers passed 11,010,048 relocation comparisons across Radeon Pro 5600M, UHD 630 and M5 Pro.
  In the M5 OpenGL pressure view, explicit interpolation agreed with the numerical reference at
  1,950 of the 1,952 disputed pixels. Hardware filtering tied the peaks at 1,780 of those pixels.
  These figures apply to the disputed pixels in this view. Keep the frontmost tie rule.
- [x] Verify integrated normal and high-precision sampling on OpenGL and MoltenVK on the three Mac GPUs,
  including fresh and resumed frames, camera returns, saved scenes and paired timings. Keep the flexible
  allocator.
- [x] Compare physical slot relocation across Radeon Pro 5600M, Intel UHD 630 and Apple M5 Pro on macOS,
  GeForce RTX 3060 Laptop on Windows and GeForce RTX 3090 on Linux. Across OpenGL and Vulkan, all
  29,983,680 pairs at 256 steps matched, counting one run per GPU and API. Matching results on both
  APIs on one GPU can reflect a shared filtering implementation.
- [x] Use 256 steps on irregular R8 caches across drivers and 8192 when every edge is a power of two.
  High precision or any edge above 2048 texels selects explicit interpolation. Other sampler rounding
  rules could still expose placement errors. Before adding an exception, reproduce the difference
  with identical texels and logical coordinates in different slots, compare with explicit interpolation
  and narrow the change to the affected configurations.
- [x] Provide an optional [driver check](PAGED_SAMPLING_TEST.md) in the application and repository.
  Each run combines the original sweep with revision 2 fragment checks, a Vulkan compute comparison
  and ten application exports per backend. The five-GPU count above covers the original sweep.
  Track the newer checks separately when collecting evidence for another driver.
- [x] Verify sampling specialization on the Radeon Pro 5600M and UHD 630 after the M5 Pro run. Both
  backends matched the earlier images and paging records, including switches back to cached variants.
  Specialization recovered the UHD Vulkan overhead on the 15-slot fixture. GPU batch time fell
  12.2% on matched transfer-free frames. Radeon Vulkan timestamps varied across launches.
  On Radeon, alternating variants in the same process reduced the median submission-to-fence
  interval by 3.6% in normal mode and increased it by 2.4% in high precision, averaged over four
  processes per mode. The corresponding render-time changes were −1.1% and +0.3%. Treat those as
  fixture results. In 22 of 128 warm frames the reported GPU time exceeded the enclosing host interval.
- [x] Prevent repeated selection of the two ends of a large volume request list. In the M5 Pro 4K test,
  a 1,680 MiB budget gave 1,024 image slots. A 2,048-pixel tile repeatedly requested 3,322 IDs and missed
  the middle 1,274 until the 100-round limit. Rotating through the requests restored the affected tile in six
  rounds. Compare PNGs against the same tile geometry with sufficient memory.
- [x] **Profile repeated brick replacement before tuning metadata further.** A 50-frame 4K camera sequence
  needed 14,200 brick uploads on the Radeon and 210,977 on the UHD 630, including 849 and 197,626 host
  restores respectively. Both modes reproduced all 50 images per device. Partial updates eliminated most
  page-table traffic but left the Intel render time nearly unchanged.
  - On the M5 Pro with 32,768 slots, the direct and 1,024-pixel exports at `88ba4d1a` restored no
    bricks. They committed 13,351 and 14,111 bricks, respectively. Each changed fill published a 108 MiB
    page table and a 4,080-byte directory. Going from 45 to 322 publications accounted for 31.37 GB
    of the 31.57 GB increase. The GPU discovery batch grew from 4.80 to 6.84 seconds.
  - With `--atlas_vk_residency_budget_bytes=1761607680` (1,024 slots) and a 64-pixel border, switching
    from 2,048 to 1,024 pixels reduced host restores from 203,953 to 27,755. Both runs read 15,902
    source bricks. Discovery passes increased from 411 to 715, but the time from recording discovery
    to parsing its results fell from 17.22 to 9.76 seconds. Paging time fell from 17.24 to 8.00 seconds.
    These are host intervals from the verbose logs. Strict budgets disable GPU timestamps.
- [x] **Reuse converted bricks during Vulkan restores.** Hold the immutable image through the upload fence
  and copy it directly into staging. In two opposite execution orders using the first seven frames at
  2,048 pixels under the same budget, each run restored 53,727 bricks and avoided an intermediate 14.08 GB
  copy on the new path. All 86 fills per run matched for demand, transfers and wait counts. Across
  the 12 fills with host restores and no source reads, total paging time fell from 403 to 264 ms on
  average. The change preserves GPU transfer volume, the 16 MiB batch target and the publication policy.
  On the full 50-frame pan, total paging time fell from 17.24 to 13.42 seconds at 2,048 pixels and
  from 8.00 to 7.29 seconds at 1,024 pixels. Total rendering time fell 5.2% and rose 4.0% respectively
  in these single comparisons. All 927 per-fill counter records matched between builds.

  The M5 Pro sweep below used the shared host bricks, the same 1,680 MiB budget, a 64-pixel border
  and full publication. Each size ran once. Each of the 200 PNGs matched its full-memory direct
  reference. All four exports issued 15,902 source requests. Render time sums engine intervals.
  Export time includes file I/O and PNG assembly without video compression.

  | Tile edge | Tiles per frame | Peak rounds | Host restores | GPU transfers (GB) | Render (s) | Export (s) |
  | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
  | 2,048 | 4 | 8 | 203,953 | 81.19 | 45.61 | 91.09 |
  | 1,080 | 8 | 2 | 42,347 | 42.99 | 36.98 | 81.32 |
  | 1,024 | 12 | 2 | 27,755 | 45.14 | 41.83 | 87.14 |
  | 768 | 15 | 1 | 12,874 | 44.72 | 46.56 | 91.58 |

  A 1,080-pixel edge covers 2,160 rows in two passes down the image. A 1,024-pixel edge adds a
  third row only 112 pixels high. At 768 pixels each tile needed a single discovery pass, but the
  extra borders and publications outweighed the savings.

- [x] **Use a 1,080-pixel tile edge for animation export.** The 64-pixel border stays in place.
  Two runs per size in opposite orders on the same M5 Pro and 30 GiB volume gave the following
  totals for 50 frames at 3840 × 2160. Paired values list runs in chronological order.
  Each PNG matched the direct reference. GPU time sums the measured render scopes. The strict
  budget disables GPU timestamps.

  | Cache slots | Edge | Render (s) | GPU (s) | Export (s) | GPU transfers (GB) |
  | ---: | ---: | ---: | ---: | ---: | ---: |
  | 1,024 | 1,024 | 41.83 / 39.61 | — | 87.14 / 84.41 | 45.14 |
  | 1,024 | 1,080 | 36.98 / 35.14 | — | 81.32 / 79.47 | 42.99 |
  | 32,768 | 1,024 | 25.65 / 25.86 | 16.50 / 16.83 | 71.13 / 70.80 | 40.17 |
  | 32,768 | 1,080 | 26.00 / 24.12 | 16.15 / 16.11 | 74.51 / 69.10 | 34.96 |

  At 32,768 slots neither tiled layout restored bricks. The first 1,080 run spent 4.12 seconds
  rendering the first output frame, compared with 2.56–2.68 seconds in the other three runs.
  Excluding that frame, 1,080 saved 4.9% and 7.0% of render time. A single 4,096-pixel tile took
  16.50 seconds to render and 57.34 seconds to export with that budget. It remains an explicit
  option for scenes that fit. The new default reduces the 4K area including borders by 5.0%,
  while a full tile with borders grows from 1,152² to 1,208². Check smaller tiles when the
  working set approaches the residency limit. Other adapters and scenes can have different optima.

  On the rebuilt application, omitting both tile flags reproduced all 50 Vulkan reference PNGs
  under the 1,680 MiB limit. All 454 fills matched the explicit 1,080 run in order, requests,
  uploads, transferred bytes and waits. With the same tile defaults, OpenGL also reproduced all
  50 of its own 4K reference PNGs. At 1920 × 1080, two Vulkan frames under both budgets matched
  across tile sizes. The number of tiles per frame fell from four to two.

  At 7680 × 4320, each run covered frames 36–39 of the same animation. Using 32 tiles
  instead of 40 cut rendering time from 7.70 / 7.82 seconds to 7.23 / 7.25 seconds under the
  limit. With ample memory the respective totals were 4.97 / 5.10 and 4.90 / 5.00 seconds.
  The ample-memory export times differed by less than 0.1 seconds in both pairs. All 32 PNGs
  matched by frame across budgets and sizes. These short runs measure a segment of one scene.
- [x] **Check whether memory capacity alone predicts a better animation layout.** On the M5 Pro
  with automatic Vulkan sizing, compare the same 50-frame 4K export in both orders. With
  the original temporary PNG settings, direct rendering took 61.23 / 57.12 seconds per export
  versus 68.96 / 69.11 seconds for eight tiles. GPU scopes totaled 11.71 / 11.70 versus
  16.15 / 16.08 seconds. Transfers fell from 34.96 to 8.60 GB. All 200 PNGs matched.

  With a 1,680 MiB limit the preferred layout changed **within the same animation**.
  These two-frame samples include memory snapshots. Each cell gives render seconds,
  maximum paging rounds per tile and total host restores.

  | 4K frames | 1,080 edge | 2,160 edge | Full frame |
  |---|---:|---:|---:|
  | 0–1 | 4.16 / 2 / 3,263 | 5.43 / 8 / 15,532 | 7.21 / 12 / 14,530 |
  | 38–39 | 1.06 / 1 / 14 | 0.77 / 2 / 29 | 1.03 / 3 / 247 |

  OpenGL and Vulkan also matched their respective frames 38–39 across layouts at 1080p,
  4K and 8K. At 8K, full-frame Vulkan scratch reached 7.05 GiB versus 0.33 GiB tiled.
  OpenGL peak process footprint rose from 11.74 to 22.62 GiB. Keep large tiles optional.
  An automatic choice would need to account for the working set along the camera path,
  per-channel caches and temporary targets.
- [x] **Reduce temporary animation tile I/O.** Compare the same 50-frame 4K Vulkan
  export on the M5 Pro, with eight tiles per frame and video encoding disabled.
  Fast PNG reduced the time to save 400 tiles from about 39 to 12 seconds. We tested
  Zstd level 1 in both execution orders with RGBA pixels and separate planes.
  Subtracting green from red and blue is reversible modulo 256 and leaves alpha intact.

  | Zstd input | Scratch MiB | Save from converted image (s) | Save directly from readback (s) |
  |---|---:|---:|---:|
  | Separate channels | 607.66 | 3.39 | — |
  | Interleaved RGBA | 374.03 | 4.59 | 2.33 |
  | Interleaved with green subtracted | 282.06 | 4.67 | 2.27 |
  | Separate planes with green subtracted | 202.42 | 2.94 | 0.73 |

  Times are two-run means from rendering completion to the last write, summed over tiles.
  The direct experiment cropped the mapped pixels, deferred alpha correction to assembly
  and skipped it for opaque tiles. All tiles in this animation were opaque. All 14
  diagnostic exports matched the final PNGs and Vulkan paging records, excluding timing
  fields. On two colored frames with a transparent background, interleaved differences
  used 6.02 MB versus 6.53 MB for planar differences and 5.88 MB for fast PNG.

  Use checksummed planar differences in [Z3DAnimationTile](../src/atlas/z3danimationtile.cpp).
  The Release build uses the existing Vulkan still-image conversion before compression.
  Warm fast-PNG runs bracketing the two Release exports averaged 41.14 seconds versus
  29.37 seconds with Zstd. Tile writes fell from 11.43 to 0.91 seconds and temporary
  storage from 265.70 to 202.42 MiB. Final PNG compression stayed unchanged. The
  OpenGL and restricted Vulkan runs also matched all 50 reference images per backend
  and their respective 334 and 454 paging records.
- [x] **Evaluate faster PNG compression for temporary video frames.** A diagnostic
  build used zlib level 4 instead of 6 for assembled animation PNGs. On the M5 Pro,
  all 108 decoded frames matched. Mean Vulkan export times exclude application
  startup and video encoding. Each workload ran in both orders.

  | Tiled animation | Pairs | Level 6 | Level 4 | File size change |
  |---|---:|---:|---:|---:|
  | 201 SWCs and three meshes, 16 frames at 4K | 2 | 3.63 s | 3.37 s | +7.8% |
  | Same view, eight frames at 8K | 2 | 5.17 s | 4.92 s | +6.4% |
  | Zoom through 69 meshes, six frames at 4K | 2 | 2.93 s | 2.75 s | +0.4% |
  | Same zoom, six frames at 8K | 4 | 8.61 s | 7.39 s | +0.3% |
  | Two images from `test.animation3d`, six frames at 4K | 4 | 2.04 s | 2.17 s | +11.5% |

  On the volume animation, time after the last tile fell from 0.30 to 0.21 s.
  Earlier work varied enough to outweigh the saving.

  A follow-up on the same device included video encoding. The table gives mean
  elapsed seconds from Atlas export start to finish, excluding process startup.
  Each workload ran at levels 6, 4 and 1, then in reverse. All 540 decoded RGBA
  frames matched their references. Each workload produced byte-identical MP4s.

  | Vulkan export including H.264 encoding | Level 6 | Level 4 | Level 1 | PNG bytes, 1 vs 6 |
  |---|---:|---:|---:|---:|
  | 30 GiB volume, 50 frames at 4K | 23.21 | 20.82 | 20.14 | −4.0% |
  | Same volume, frames 15–20 | 8.90 | 7.73 | 7.47 | −4.3% |
  | 201 SWCs and three meshes, 16 frames at 4K | 4.19 | 3.93 | 3.83 | +26.8% |
  | Zoom through 69 meshes, six frames at 4K | 3.58 | 3.41 | 3.26 | +12.5% |
  | Same zoom at 8K | 10.72 | 9.57 | 9.07 | +14.0% |
  | Two images from `test.animation3d`, six frames at 4K | 2.59 | 2.26 | 2.18 | +45.3% |

  Use level 1 for disposable frames. Retained PNGs keep the existing compression.
  A separate comparison of the two Release builds ran in both orders without
  collecting temporary frames. The 50-frame Vulkan export took 22.34 → 19.91 s.
  The interval between the last tile and encoder launch fell from 3.37 to 1.11 s.
  On OpenGL, frames 15–20 took 10.12 → 8.81 s. MP4s matched within each backend.
- [x] **Overlap tiled mesh rendering and PNG writes.** On the M5 Pro, starting
  disk-backed assembly early reduced peak scratch space on the six-frame 8K
  mesh zoom from about 83 to 26 MiB. Vulkan export time barely changed
  (8.43 → 8.36 s). Reusing still-image assembly removed tile files altogether.
  The following comparisons use the same 69 meshes from `testsene7.scene` and
  average both execution orders. Times exclude process startup. Both builds
  use fast PNG compression only for temporary video frames.

  | Export | Assemble after rendering | Assemble in memory |
  |---|---:|---:|
  | Vulkan, 18 PNGs at 4K | 5.18 s | 4.66 s |
  | Vulkan, six PNGs zooming in at 8K | 8.20 s | 7.71 s |
  | Vulkan, same poses in reverse | 8.44 s | 6.32 s |
  | Vulkan, zooming in at 8K with H.264 encoding | 9.15 s | 8.44 s |
  | OpenGL, six PNGs zooming in at 8K | 22.44 s | 21.83 s |

  The closest view was the most expensive PNG to write. Rendering it first
  allowed more of that work to overlap. Mean peak process footprint grew by
  149 MiB on the forward Vulkan PNG run and 353 MiB in reverse. At 8K a
  1 GiB host sizing budget kept disk-backed assembly and 2 GiB allowed two
  frames in flight. The final build matched all 124 reference PNGs and the
  six-frame 8K video byte for byte, including separate checks of volume
  traversal and a legacy backend switch. See `MeshLodExportRequiresVisibleRows`
  for cancellation, failed writes and immediate retry.
- [x] **Match Vulkan raster discovery to the active outputs.** Interactive raster discovery uses
  two RGBA32UI targets by default. The fragment module writes exactly the leased count and traverses
  up to four IDs per target. At an unscaled 3840 × 2160 this requires 253 MiB instead of 1,013 MiB
  for eight outputs, before allocation overhead. Captures keep the full configured count. Slices
  and planar views use one output. On the M5 Pro the move-and-resize test exercised counts
  one through eight and the uncapped setting. All five compaction methods agreed in 50 discovery
  passes. Switching the same resolution from eight outputs to two also released the six unused
  attachments in the scratch residency regression.
- [x] **Bound the compacted ID list without losing requests.** Keep the bitset over the complete ID
  domain and reserve at most one unique ID per active input lane. Raw append methods can repeat IDs
  across workgroups and attachments. Reserve all of their lanes and check device limits before
  allocation. The collision regression fills 2,176 raw entries from 1,024 distinct IDs.
- [x] **Reuse brick bounds during discovery and empty-space traversal.** On the M5 Pro, two
  50-frame 4K exports per build in opposite orders reduced the Vulkan discovery, compaction
  and bounding-box batch from 6.02 to 2.44 seconds on average. Total timed GPU work fell from
  13.74 to 9.94 seconds. Rendering fell from 21.81 to 18.34 seconds with automatic residency,
  from 32.96 to 30.65 seconds at 1,680 MiB and from 22.88 to 18.80 seconds on OpenGL.
  Each run reproduced its backend's PNGs and all non-timing paging records.
- [x] **Prevent stalled FP32 steps and preserve the exit sample.** Both M5 Pro backends
  matched the CPU reference on 8,192 ordinary and 8,192 long-ray traversal probes. Plain
  addition would stall at 6,129 of the deliberately difficult starting positions. Compile
  the guard separately. On MoltenVK a disabled specialization constant still increased
  block discovery time from 2.45 to 2.72 seconds over 50 frames. The endpoint regression
  puts the only bright plane in the 33rd brick. Both APIs load it and match the reversed view.
- [x] **Distinguish samples from block passes.** The nested 255 × 255 limit counts samples in a
  single resident volume and block passes in paged traversal. A mapped pass covers up to 255
  samples. An FP32 CPU replay at rate 20 took 40,944 samples through a 2,048-voxel resident edge.
  Crossing the 30 GiB image's 25,395-voxel axis took 424 block passes at rate two and 2,117 at
  rate 20 in both directions. This assumes a fixed level, 60-voxel interiors, all bricks mapped
  and no early termination.

  A synthetic million-voxel axis at rate 20 needed 72,917 passes with the progress guard.
  The 65,025-pass budget left the forward ray at voxel 881,625. This models a possible
  loss of detail even when every step advances. It is a CPU stress case. Keep the limits
  pending evidence of an affected GPU workload and a bounded recovery path.
- [x] **Retain the current tile border.** With 1,080-pixel tiles, a 16-pixel trial reproduced
  the 50 volume PNGs under both Vulkan budgets. At 1,680 MiB host restores fell from 42,347
  to 11,746. With automatic residency transferred bytes increased from 34.96 to 35.60 GB.
  Volume-only agreement cannot establish that a smaller border preserves lines, meshes,
  annotations, transparent geometry, antialiasing and glow at tile corners.
- [x] **Match the full frame at supersampled volume edges.** A guarded tile
  could interpolate with samples outside the output when enlarging an image
  layer for 2×2 composition. Clamping at the full frame fixed a 22-level
  checkerboard corner error on both APIs. On the M5 Pro, all 33 MIP and
  mixed-scene frames matched their untiled references. The two planar
  frames retained differences of at most one level. All 35 untiled images
  and all tiled interiors matched the previous build.

  All eight 4K MIP frames per API matched the single-target exports.
  With four runs per build in both orders, median PNG export time changed
  by less than 0.1% on both APIs. One slower Vulkan run raised the mean
  by 2.9%. These timings cover the synthetic volume on the M5 Pro.

## 4. Reduce interaction latency and clarify ownership

- [x] **Trace direct canvas interaction through Qt paint.** On the M5 Pro, a diagnostic Release build paired
  each input with the frame token actually painted. It recorded monotonic times at dispatch, Vulkan submission,
  fence observation, accepted publication, Qt conversion and paint completion. This excludes display scanout.
  The main stalls came from starting refinement between moves and repeatedly cancelling slow previews.
- [x] **Keep previews moving during navigation and resize.** [Smooth navigation](USER_GUIDE.md#62-camera-navigation)
  is the default for single-device views. Two opposite-order runs on the M5 Pro used a 30 GiB volume at
  1280 × 960 with input about every 16 ms. With the bounded Vulkan wait below, Qt painted 51 → 104 of 104
  camera positions during motion under automatic budgeting and 55 → 104 at 1,680 MiB. Median time from the
  end of motion to full detail rose by 25 and 18 ms respectively. All 20 settled-image pairs matched, including
  resize. Immediate refinement sometimes began paging before cancellation, so intermediate work varied.
  The earlier OpenGL comparison improved from 96 to 104 positions. Repeat on slower devices and longer gestures.
- [x] **Bound pending local reads during Vulkan refinement.** A cancelled read can leave the uploader
  waiting for a result. Wake it on cancellation, limit in-flight local bricks to the CPU pool width
  and keep the metadata generation when releasing reservations is the only change. Reading tiles
  sequentially inside each brick slowed full detail after rotation, so keep parallel tile reads.
  Two opposite-order M5 Pro runs used the 30 GiB MIP and Z slice at 1280 × 960. With moves about
  52 ms apart, Qt painted 161 → 208 of 208 positions and input-to-paint p95 fell from 61 to 29 ms.
  At 33 ms both painted all 208. All 96 settled positions matched in pixels, reads and rounds.
  Repeat on the Radeon with brief pauses and compare time to full detail after release.
- [x] **Trace refinement after releasing a rotation.** On the M5 Pro, the first full-detail pass on
  a 30 GiB DEFLATE volume read over a thousand source chunks. In four paired Vulkan runs, using
  OpenEXRCore's buffer decoder reduced median release-to-paint time from 110 to 95 ms. Both builds
  painted all 208 moving previews. OpenGL timings varied. Repeat on the Intel Mac with the same
  source compression. Shortening the completion polling interval yielded little benefit.
- [x] **Reduce repeated work assembling local bricks.** Reuse completed regions after late cancellation,
  trim only the unused tail of padded cubic Z reductions and order overlapping tile writes. In four
  paired M5 Pro runs with fresh disk caches and the same decoder, median Vulkan release-to-paint
  time after smooth rotation fell from 94 to 70 ms. Both builds painted 208 of 208 moves. OpenGL
  improved in three pairs. Serializing a whole 8192 × 8192 plane took 152 ms versus 22 ms for
  disjoint parallel reads. Keep XY parallelism where the reader can prove exact bounds. Repeat on
  a stitched CZI mosaic and on the Intel Mac before drawing broader performance conclusions.
- [x] **Let slower geometry previews reach the screen.** Sharing the 32 ms idle interval with the preview
  deadline cancelled every rotation and pan preview on the 201-SWC dual-depth-peeling scene. Giving a
  preview up to 100 ms before requesting cancellation and cancelling outdated work on release restored
  13 updates across two runs at 1,680 MiB and 14 with automatic budgeting. The longest camera gap fell
  from 322 ms to 136–141 ms. Full detail after motion took another 10–17 ms. Expensive resizes can still
  stall. A 200 ms limit delayed the settled resize without consistently improving feedback.
- [x] **Recheck volume navigation with the longer preview deadline.** Varying only that deadline in
  opposite orders on the M5 Pro preserved all 104 camera positions at 16 ms input spacing on the
  1,280 × 960 volume view under both Vulkan budgets and OpenGL. Neither deadline fired at this size.
  At 2,560 × 1,920 the shorter timer fired mostly during resize. All 80 paired settled captures matched
  across the 32 runs. The idle interval before refinement stays at 32 ms.
- [x] **Keep large Vulkan resizes responsive.** Finish pending previews before changing the target revision.
  Keep size notifications immediate for capture and input. On the M5 Pro, four 20-step drags between
  2,496 × 1,728 and 3,136 × 1,968 at 16 ms intervals showed 52 fresh frames on the 30 GiB volume
  with automatic budgeting, up from zero. At 1,680 MiB both versions showed 48. Leaving the image at
  native size can briefly expose the canvas edges during enlargement. It reduced median Qt paint time
  from 1.65 to 0.50 ms on the automatic volume compared with stretching the previous image. All 24
  paired images matched across the volume, transparent mesh and OpenGL checks.
- [x] **Match Qt's physical canvas size at fractional scales.** At 125%, a 902 × 582 logical viewport now
  renders all 1,128 × 728 pixels. Truncation had left the last row and column uncovered. On the M5 Pro,
  all 20 OpenGL and Vulkan viewport captures matched the rendered pixels at simulated scales from 100%
  to 200%. Mesh picking and current-size captures passed, and fixed exports stayed at 513 × 321.
- [x] **Wake on mandatory Vulkan fence completion.** Strict residency split each painted volume preview into
  nine synchronous submissions. Sleeping after each unsuccessful poll delayed even short passes. Enabling
  strict scheduling with the original 32,768 slots reproduced the delay. A bounded fence wait preserves every
  submission and completion boundary. On the M5 Pro with smooth navigation and a 1,680 MiB budget, median
  input-to-Qt-paint time fell from 23.77 to 8.13 ms across opposite execution orders. With automatic budgeting
  the preview had two asynchronous submissions and the median stayed near 8.4 ms. All 40 settled-image pairs
  matched across the wait comparisons, including rapid input, resize, one frame in flight and a mesh with slices.
- [x] **Submit the final RGBA8 conversion and readback together.** The readback uses the conversion's output
  and requires no intervening CPU decision. Across 56 completed strict-budget export passes on the M5 Pro,
  submissions and waits fell from 520 to 464. Staging bytes, readback bytes and reclaim counts matched.
  Automatic scheduling already combined these passes. In moving previews the interval from the preceding
  completion to publication fell by about 0.15 ms. Whole-frame timing varied between runs.
  Weighted average, dual depth peeling, puncta and both short animation ranges matched exactly. PPLL differed
  by one level at a few pixels, also seen between repeats of either build.
- [x] **Check still-export tile sizing under pressure.** Before adaptive subdivision, on the M5 Pro with
  a 1,680 MiB Vulkan cap and a 128-pixel border, 4K dual depth peeling and PPLL failed at 2,048 and finished at 1,080.
  At 8K, PPLL still failed at 1,080 and finished at 768. With automatic budgeting the smaller tiles
  reduced peak memory at 4K but added work on some scenes. Keep the existing defaults.
  At 4K both layouts matched the untiled axis and tile-spanning geometry on both APIs. The isolated
  Vulkan SWC and puncta layers also matched. On the isolated mesh, 32 pixels differed by more than
  one level between tile sizes. Only one lay within two pixels of a tile boundary.
- [x] **Isolate mesh differences between tile layouts.** In 18 frames of `testscene2.scene` at
  1280 × 960, Vulkan subdivision at 512 MiB changed 58 pixels by more than ten levels. All
  58 reproduced with just the meshes and with lighting disabled. The isolated SWCs matched.
  Counting fragments per mesh, facing and antialiasing sample at matching region sizes
  showed exactly one front and one back fragment gained or lost at the same sample in
  every case. In 11 cases that mesh still covered the sample. The nearest change was
  7.5 pixels from a split. Keep the border and depth comparisons unchanged.
- [x] **Test full-frame mesh projection with a shifted viewport.** On the M5 Pro the mixed
  scene above went from 58 to 6 pixels over ten levels of difference against the untiled
  reference. At a fixed 640-pixel tile it went from 46 to 4. Across six 4K frames with
  69 streamed meshes from `testsene7.scene`, the count fell from 841 to 305. Of these,
  137 were new. Median export time changed by less than 1% on both tiled workloads.
  Stereo, clipping, guard-dependent glow and fallback beyond the viewport limit have
  separate checks. The wide mesh experiment below exposed a coverage problem with this approach.
- [x] **Check wide mesh coverage against projected geometry.**
  [Vulkan viewport limits](https://docs.vulkan.org/spec/latest/chapters/limits.html)
  allow negative origins within the device bounds. Atlas previously limited the shifted
  projection to 16,384 draw pixels per axis, including supersampling. That empirical
  safeguard did not guarantee coverage. On the M5 Pro with MoltenVK 1.4.2 the
  device reported 32,768 pixels per axis. The earlier 16384 × 482 test at 2×2
  found 19,822 pixels over ten levels versus 30 with cropped projection.

  A smaller case also failed within the safeguard. Render a 7680 × 128 strip at
  2×2 using a 30° vertical field of view, looking along +Z with −Y up. Connect
  the vertical edges at (X, Z) = (−6360, 145) and (6360, 238), each spanning
  Y = −31 to 30. With 1080-pixel tiles and a 16-pixel guard, at column 6897
  the bottom edge projects to Y ≈ 97.92 from the top. Pixel (6897, 99) was
  fully opaque with the shifted viewport and clear with either crop method.
  A native Metal test with precomputed positions, constant depth and no lighting
  also reproduced the earlier shallow quad's coverage on all ten widths compared. The discrepancy
  survives removing the Atlas camera and MoltenVK. Its cause remains open.

  Two experiments eliminated the large strip errors. Both regressed agreement
  with the untiled reference in a six-frame 4K zoom through 69 streamed meshes
  from `testsene7.scene` at 2×2. Four warm PNG exports per variant on the M5 Pro
  gave the following results.

  | Vulkan projection | Alpha differences | Pixels over ten levels | Median export |
  |---|---:|---:|---:|
  | Original shifted viewport | 284 | 1,060 | 3.238 s |
  | Crop above 6,144 draw pixels | 1,086 | 3,337 | 3.241 s |
  | Full camera followed by a vertex shader crop | 337 | 1,175 | 3.231 s |

- [x] **Use a common mesh projection with a local clip-space crop.** In a second Atlas
  fixture, place a strip of 320-pixel-wide quads two output pixels below the long edge
  at matching depths. Pan the camera and its target together by −0.1 world units in Y
  per frame for 17 frames. On the same device the shifted viewport closed the gap in
  960 columns initially, including 418 consecutive columns. In 1,592 columns the gap
  opened and closed during the pan. Both crop methods kept it open throughout on both
  APIs. Two equally long edges retained the gap even with the shifted viewport.

  The second `testsene7.scene` sequence combined a pan, rotation and zoom. The table
  counts pixels with different alpha relative to each backend's own untiled export
  at 2×2 supersampling. These counts measure agreement. The geometric checks above
  establish whether a gap should be visible.

  | Workload | Shifted viewport | Cropped camera | Shared vertex crop |
  |---|---:|---:|---:|
  | Vulkan 4K, six frames | 251 | 503 | 280 |
  | OpenGL 4K, six frames | — | 507 | 284 |
  | Vulkan 8K, two frames | 313 | 656 | 332 |
  | OpenGL 8K, two frames | — | 652 | 336 |
  | Vulkan PPLL 4K, two translucent frames | 194 | 414 | 237 |
  | Vulkan DDP 4K, two translucent frames | 631 | 880 | 670 |
  | OpenGL DDP 4K, two translucent frames | — | 972 | 776 |

  No pixel switched between fully opaque and fully transparent in these comparisons.
  Across APIs, tiled alpha differences fell from 462 to 26 at 4K and from 511 to 17
  at 8K on the opaque sequence. The recorded LOD preload counts and bytes agreed.
  All 51 wide synthetic frames matched across APIs with the shared crop, up from
  five with the previous paths.

  Four warm 4K PNG exports per configuration in alternating orders took a median
  2.484 s → 2.488 s on Vulkan and 3.304 s → 3.293 s on OpenGL. Summed Vulkan GPU
  scopes moved from 107.84 to 108.10 ms per export. A separate OpenGL draw of
  460,800 triangles with the application vertex shaders took 0.340 → 0.339 ms
  for a guarded supersampled tile (48 samples per variant). These small changes
  were within run-to-run variation.
- [x] **Stabilize PPLL color at coincident surfaces.** On the M5 Pro, eight visits to
  each of two 4K views of 69 translucent meshes from `testsene7.scene` exposed 616
  varying pixel positions across the two views. Every one contained different colors
  at identical stored depth. At (2059, 709), reversing the append order changed red
  from 73 to 91. Combining the tied fragments as one layer gave 82 on every visit.
  All eight untiled visits and five tiled visits matched within each configuration.
  Comparing the two untiled reference frames before and after the change, alpha
  matched everywhere and RGB changed only at pixels containing exact ties.

  With 201 SWCs and three meshes from `testscene2.scene`, the 72 stationary
  4K PNGs changed from 72 distinct images to one. At 2×2 supersampling and
  80,687,171 fragments per frame, median GPU time rose from 45.29 to 45.66 ms
  across four runs per build, excluding the first two frames of each run.
  With default tiling and profiling off, two runs per build in opposite orders
  averaged 3.66 → 3.67 s for 16 frames at 4K and 5.10 → 5.12 s for eight at 8K.
  Both differences were within run-to-run variation.
  Comparing the first frame per build at each size, the new blend also changed
  some previously stable colors. All 135,491 changed pixels at 4K and 511,938
  at 8K contained differently colored fragments tied in depth. Only 18 and 83
  pixels respectively changed by more than ten levels in any channel. Alpha matched.

  The cost grows when many surfaces coincide. For 33 full-screen layers at
  640 × 480, the GPU batch containing resolve took 2.35 → 7.23 ms at identical
  depth and 4.80 → 5.30 ms at distinct depths. The latter images matched the
  original, as did stacks of 8, 32 and 96 layers at distinct depths.
- [x] **Isolate residual mesh differences.** The earlier 305 outliers used the shifted
  viewport. With the shared crop, repeat the opaque `testsene7.scene` pan, rotation
  and zoom above on the M5 Pro. Compare untiled output with 1,080-pixel tiles and
  a 64-pixel border at 2×2 supersampling. The recorded LOD rows and bytes matched.
  For each output pixel differing by more than ten levels in any channel, inspect
  the supersample with the largest difference. Keep the lighting calculation live
  in diagnostic shaders and verify sample coverage against the original draw.
  Removing lighting changed coverage at 57 of the sampled 4K locations.

  | First difference at the selected Vulkan sample | 4K, six frames | 8K, two frames |
  |---|---:|---:|
  | Covered in only one layout | 257 | 325 |
  | Different mesh | 105 | 134 |
  | Same mesh, opposite facing | 298 | 290 |
  | Same mesh and facing, different triangle fingerprint | 93 | 102 |
  | Total | 753 | 851 |

  At matching coverage, mesh, facing and vertex fingerprints, the sampled colors
  differed by at most two levels. Only four 4K and two 8K outliers were within two
  pixels of a seam. OpenGL had 778 and 848 outliers respectively. Neither backend
  showed a need for wider guards in this experiment.

  In separate 4K front-only and back-only draws, every original winning depth
  matched the nearer available depth. Among 310 samples that switched facing
  within one mesh and changed by more than ten levels, 143 had competing depths
  at most one float step apart in both layouts. Keep strict depth testing.
  These comparisons identify changes in visibility without establishing which
  rasterization is closer to the underlying geometry.
- [x] **Keep the mesh fog gradient continuous across tiles.** Check linear, exponential and
  squared exponential modes. In nine 840 × 632 supersampled frames with contrasting fog colors,
  all Vulkan pixels and all but one OpenGL pixel were within ten levels of the untiled frame.
  Vulkan also needs the geometry height before downsampling for untiled exports.
- [x] **Apply scene fog to Vulkan spheres and cones.** On the M5 Pro, changing fog previously
  left the Vulkan SWC image untouched. All three fog modes now affect all 45,655 covered
  pixels of the stationary 201-SWC view on both backends. Switching fog off restores the
  opaque frame exactly. The tiled geometry tests check attenuation at the picked surface
  depth, alpha, object identity and the independent orientation arrows.
- [x] **Link OpenGL geometry programs on demand.** In the M5 Pro export of `testscene2.scene`,
  links fell from 25,360 to 424. Without instrumentation, mean process time in opposite orders
  fell from 12.58 to 2.05 seconds and peak footprint fell by 560 MiB. In the 201-SWC animation
  with four fog changes, export time fell from 21.31 to 2.13 seconds. With fog disabled the
  first draw took 557 ms instead of 275 ms, but the time from starting the animation command
  through that draw fell from 6.75 to 1.64 seconds. In two 90-frame runs per build the median
  after the first frame stayed within 1% (26.33 and 26.11 ms). All paired captures matched.
- [x] **Isolate PPLL color differences on repeated views.** Across 18 stationary 420 × 316
  frames of 201 half-transparent SWCs at 2×2 supersampling, all nine varying pixels contained
  fragments with identical depth and different colors. Opacity stayed fixed. Each pixel's
  fragment count agreed with its number of writes. On the M5 Pro, all 694 changed
  pixel observations across three settled Qt views also had exact depth ties. The
  production sort and the private short-list experiment marked the same pixels.
  A diagnostic assigning the same shade only to tied fragments eliminated the variation, including
  on return from fog. This isolated the cause before the coincident-layer change.
- [x] **Check peeling capacity before resizing Vulkan targets.** At 512 MiB, the six-frame
  2560 × 1280 mixed export requested 1280-pixel tiles with a 64-pixel guard and 2×2 supersampling.
  The two required slots originally needed 544.5 MiB. Rejecting all 12 parent regions before target
  replacement saved 4,776 draws and reduced mesh staging from 79.7 to 5.1 MiB. In four paired
  M5 Pro runs with verbose logging off, median export fell from 4.27 to 1.76 seconds
  with matching frames.
  Skipping only the opaque draws still caused repeated evictions and was slower.
- [x] **Limit Vulkan geometry cache lookups to the requested stream.** On the M5 Pro,
  six-frame exports of the mixed scene at 512 MiB fell from 1.93 to 1.65 seconds at
  640-pixel tiles, 2.11 to 1.85 at 720, and 1.78 to 1.59 at 1280. Both 1080-pixel
  tests stayed within 1% and logged no static geometry evictions in the diagnostic runs.
  All 168 timed frames matched their respective layout references. In repeated two-frame
  720-pixel checks both builds logged either 1,806 or 1,808 evictions with identical images.
- [x] **Reduce depth-peeling memory on both backends.** Reusing the temporary back color saves
  44.5 MiB per 1080-pixel tile with a 64-pixel guard and 2×2 supersampling. On the M5 Pro,
  a 1280-pixel tile now needs 484 MiB for peeling and the scene. The resolve and readback
  bring that to 521.8 MiB. Budgeting deferred Vulkan images at allocation fixed a premature
  refusal during readback. Allowing room for the final copy also avoided repeatedly evicting
  leased targets at 512 MiB.
- [x] **Avoid repeated opaque draws before subdivision.** In the six-frame 2160 × 2160 mixed
  export, 320 MiB of cached geometry and 356.3 MiB of scene and peeling targets exceeded
  the 512 MiB budget. After the first refusal, checking current residency before resizing
  preserved the smaller targets for the other 23 parent regions. The same scene fit at
  677 MiB. The regression raises the budget within one session to check recovery.
  Across 39 exports with mixed, translucent and stay-on-top geometry, all 423 regions
  matched the original renderer at the same tile boundaries. At 3840 × 2160 and 512 MiB,
  45 of 48 refusals moved ahead of the opaque draw. Mean export time in opposite orders
  fell from 3.18 to 2.83 seconds. Automatic budgeting stayed within 1% at 1.85 and
  1.84 seconds. All paired 4K frames matched.
  Across both timing orders, all 120 frames matched the previous build at the same tile
  boundaries. Two layouts changed subdivision. Across one run of each, 850 pixels changed
  relative to the previous subdivisions, one by more than ten levels.
- [x] **Check peak memory when a larger tile first fits.** With the previous change,
  the 704 MiB mixed 2160 × 2160 export stopped splitting 1080-pixel tiles. It took
  1.70 seconds instead of 1.96, while peak process footprint rose from 2311 to 2808 MiB.
  In two-frame M5 Pro traces, neither 1080 nor 540 backed up or restored any scratch
  images. Peak live Vulkan allocations sampled at submission boundaries were 1185 and
  884 MiB respectively, including staging outside the residency budget. Changing allocator
  block sizes did not reliably lower peak process memory.
- [x] **Pack Vulkan geometry uploads under strict budgets.** In the same two-frame
  1080-pixel test, the first 284 MiB of geometry occupied 303 MiB of upload pages
  instead of 383. Page allocations fell from 1746 to 235 across the export.
  With on-demand readback, opposite-order six-frame runs at 704 MiB averaged
  1.535 seconds and 2632 MiB peak process footprint, down from 1.595 seconds
  and 2752 MiB. At 4K the peak fell by 68 MiB with similar timing. Automatic
  4K exports took 1.797 seconds on both builds. All 180 paired timing frames
  and 26 validation frames matched at identical tile boundaries.
- [x] **Keep geometry resident through the final transparency passes.** A mixed scene
  at 744 MiB could finish peeling but needed another target to combine opaque and
  transparent layers. Evicting individual streams rarely freed a shared buffer immediately.
  After convergence the final pass needs just three of the seven peeling attachments.
  Discarding the other four under pressure freed 178 MiB at 1080 with a 64-pixel border
  and 2×2 supersampling. Keep room for the previously published image on the next tile.
  In two-frame M5 Pro tests, geometry staged at 704 and 744 MiB fell from 616 and
  1721 MiB respectively to 291 MiB each. At 4K and 744 MiB it fell from 2468 to 291 MiB.
  Of 53 cases, 30 eliminated broker geometry evictions and 23 retained their previous
  upload volume. All 106 frames and 52 subdivision requests matched the staging baseline.
  In opposite-order six-frame exports at 744 MiB, mean export time fell from 2.154 to
  1.297 seconds at 2160 × 2160 and from 3.189 to 1.919 seconds at 4K. With automatic
  budgeting, 4K took 1.742 and 1.716 seconds respectively. Across 14 automatic-budget
  pairs at 2160 × 2160, export time rose 0.9% while summed GPU time fell 0.15%.
  All 216 paired timing frames matched. These measurements exclude video compression.
- [x] **Prioritize PPLL and shared geometry work.** Use PPLL for the primary Vulkan
  measurement and keep DDP for OpenGL comparisons and scenes limited by fragment storage.
  With 201 half-transparent SWCs and three meshes at 840 × 632 on the M5 Pro, Qt painted
  54 rotation and 38 pan updates during two drags per gesture. Vulkan DDP first updated
  after release. Compare how many views reach the screen during motion as well as how
  soon the final view appears.

  A Vulkan DDP experiment saved 31–41% on six-frame 4K Stay On Top exports at 744 MiB.
  It needed separate rules for overlay depth, glow and previous outputs. Defer those
  changes. The stationary PPLL test below isolates the effect of a previous output
  on subdivision without changing overlay or glow rules.
- [x] **Preserve slice detail during export when the working set exceeds capacity.** On the M5 Pro
  at 4K and 1,680 MiB, preview substitution on the 30 GiB volume changed 1,896,509 Vulkan pixels
  with the default still layout. The maximum difference from automatic budgeting fell from 224
  to one level after subdividing only incomplete regions. At matching tile boundaries the synthetic
  colormap and planar captures reproduced the larger-cache reference exactly on both APIs.
  See the `RetriesOverCapacitySliceCaptures` tests for worker readback, current-view capture,
  interactive fallback and failure without overwriting an existing image.
- [x] **Check transparency memory before submitting a Vulkan export pass.** Subdivide a region when
  depth peeling or the PPLL count or store pass cannot fit. The count readback gives the storage
  requirement for that view. Account for all device-local PPLL buffers and retire the active slot
  after completion under a strict budget. Descriptor caches must distinguish buffers even when Vulkan reuses a handle.
  On the M5 Pro at 1,680 MiB, both modes completed 4K and 8K exports with the original border.
  Replaying the same subdivisions with automatic budgeting matched exactly for depth peeling and
  within one level for PPLL. Different region boundaries still produce small rasterization differences.
  Starting at 1,080 saved 13–15% of the 8K tile phase under pressure but cost 16% on automatic PPLL.
- [x] **Check PPLL capacity in the interactive view.** Check device limits and strict residency
  before counting fragments and before allocating their records. Exports can subdivide. An
  interactive refusal leaves the result invalid and allows the next change to request a frame.
  With a 1,680 MiB cap on the M5 Pro, the 3,200 × 1,800 SWC and mesh view exceeded the budget.
  Resizing to 1,280 × 720 displayed the new view and all 12 subsequent drag updates. The old
  window stayed blank. Both automatic and capped exports reproduced their own previous 4K PNGs.
- [x] **Reclaim idle brick caches before refusing transparency.** Once image layers are
  complete and submissions have retired, the compositor can release unpinned brick caches
  if they can cover the remaining shortfall. Keep the hard budget and recheck it before
  submitting. On the M5 Pro, the 4K PPLL version of `testscene1.scene` previously failed
  at 1,680 MiB during store and at 2,048 and 2,400 MiB during count. All 36 previews and
  36 refinements matched the original renderer with more headroom and the same sampling
  grid. Automatic and constrained layouts used different grids. With high precision,
  the 1,680 and 2,048 MiB runs also matched automatic rendering.
- [x] **Recover an untiled view when brick reclamation is insufficient.** The 4K mixed
  PPLL zoom at 1,680 MiB stopped on the seventh view with fixed grids and on the fifth
  with adaptive grids. After submissions retire, the compositor can back up unrelated
  scratch targets to the host and recheck the budget. All 12 previews and 12 refinements
  matched the 2,048 MiB run. This required eight releases of 94.9 MiB each during the
  close zoom. Ordinary pans needed none. Keep subdivision for tiles.
- [x] **Return interactive transparency targets to the pool under strict budgets.**
  A completed depth peel left its targets leased. At 4K and 1,680 MiB the next camera
  move failed during volume refinement, and switching to PPLL failed during count.
  Returning the targets after submission fixed both. The pool can reuse the backing
  until another pass needs the space. All 12 ordinary 4K exports matched, including
  the mixed scene with three transparency methods and the 30 GiB volume.
- [x] **Preserve saved camera poses at interior keys and during stationary Center segments.**
  Reconstructing the eye from the rotation and distance shifted a held 4K view even without subdivision.
  Restoring the key directly kept repeated poses identical for depth peeling and within one level for
  PPLL. Spline motion between keys remains unchanged.
- [x] **Keep sphere and cone shading stable across tiles.** A segment covering an entire tile
  could disappear. Interpolation across the proxy also changed the ray as the tile moved. Both
  backends now evaluate the same full-frame ray per eye. The proxy bounds cover the silhouette
  even when a segment crosses the eye plane. See `Z3DGeometryTest` for picking, depth, end-on caps,
  orthographic, stereo and supersampling checks.
  On the M5 Pro, the isolated 4K SWC and puncta layers of `testscene5.scene` matched each backend's
  untiled image at both 1,080 and 2,048. Previously the 1,080 SWC comparison differed at 577,093 Vulkan
  and 419,607 OpenGL pixels. Both APIs missed the same two of 468,778 pixels in an independent
  double-precision diagonal reference at every layout. Both centers were within 0.0001 pixel of
  the mathematical silhouette. At 1,680 MiB, Vulkan matched the automatic budget on both layers
  and on the SWCs from `testscene3.scene` at 1,080.
  In opposite-order stationary 4K comparisons on those two `testscene5.scene` layers, Vulkan GPU
  time fell 3.1% for SWCs and 3.7% for puncta. OpenGL frame rendering took 2.1% longer for SWCs
  and 1.7% less time for puncta. These compare each backend against its own previous shaders.
- [x] **Keep gradients stable across tiles.** Normalizing within each tile shifted the midpoint of a
  113 × 113 ramp by one color level on OpenGL and on Vulkan without supersampling. Using the full
  pixel position first restored all 20 gradient and solid-color comparisons on the M5 Pro and kept
  the untiled references unchanged. It also restored red at (1925, 1099) from 128 to 129 in the
  4K OpenGL SWC export from `testscene3.scene` with weighted average and 2×2 supersampling.
  See `Z3DGeometryTest.*TiledGradientBackground`.
- [x] **Allocate Vulkan readback buffers on demand.** A single 1208 × 1208 color readback
  now needs 5.6 MiB of mapped buffers instead of 16.7 MiB in the M5 Pro diagnostic.
  The allocator still reserved the same backing block. Qt conversion typically took about
  half a millisecond and lock waits were small. Defer canvas ownership changes.
- [x] **Remove the wait between a background and geometry on the same target.** In the six-frame
  4K zoom through 69 meshes on the M5 Pro, Atlas issued 102 submissions and waits under strict
  budgets, down from 150. Automatic mode already submitted once per tile (48 total). All six frames matched at
  each of seven strict budgets. At 960 × 720, the mean of the two run medians fell from 4.83 to
  4.36 ms at 1,536 MiB and from 4.86 to 4.16 ms at 2,048 MiB. Total 4K rendering time fell
  10% across two opposite-order pairs at 2,048 MiB. At 1,536 MiB the four pairs ranged from
  8% faster to 7% slower. Combining the render passes showed no consistent additional benefit.
- [x] **Keep ordered submissions.** With automatic residency, each completed SWC and mesh
  frame needed only the PPLL count readback and final image submission. Require a trace
  showing a redundant boundary before introducing a general dependency graph.
- [x] **Measure the final volume draw and bounding box together.** Both use the same color
  and depth targets. On the M5 Pro at 1,680 MiB, grouping them reduced waits from 324 to
  288 for 12 spaced camera moves at 3,200 × 1,800 and from 94 to 79 for a 4K still of the
  30 GiB volume. All 36 displayed frames matched and sampled peak Metal allocation was
  unchanged. Automatic residency already grouped them and all 24 frames matched. Across
  four pairs covering both execution orders, the mean of the preview medians fell from
  37.42 to 37.23 ms. Full refinement and 4K rendering showed no consistent speedup.
- [x] **Reuse completed volume targets across images.** On the M5 Pro, 12 spaced camera
  moves at 3,200 × 1,800 in `testscene1.scene` reuploaded 1.87 GB of static geometry at
  1,680 MiB. Returning finished accumulators to the pool eliminated those uploads without
  changing eviction order. At 3,072 MiB it also eliminated 3,979 host restores. Across
  both execution orders, time to the refined frame fell from 183 to 125 ms at
  1,680 MiB and from 144 to 70 ms at 3,072 MiB (mean of run medians, offscreen Qt).
  Warm 4K rendering fell from 307 to 207 ms per still at 1,680 MiB and from 120 to
  111 ms at automatic residency, excluding encoding.
  All 96 preview and refined frames matched at their respective budgets, including
  2,048 MiB and automatic residency.
- [x] **Check volume scratch capacity before recording raster discovery.** Two 4K exports
  of the 30 GiB scene previously failed during submission. With the original 128-pixel
  border, subdivision produced ten regions at 768 MiB and seven at 1,024 MiB. Both PNGs
  matched the previous renderer forced to use the same regions. Against uniform 1,024-pixel
  tiles, 67 and 435 pixels differed respectively, all on the bounding box. Hiding the box
  restored exact agreement. This check catches passes whose required textures alone exceed
  a strict budget. Allocation overhead or other pinned resources can still exhaust memory.
- [x] **Check the volume draw as well as discovery under strict budgets.** Compute skipped
  the raster target check and four oversized captures failed during refinement. Estimate the
  larger of the two texture footprints before the first request for each channel. On the
  M5 Pro, all five 4096² and 5120² captures of the 30 GiB scene matched raster at 1,680
  or 2,048 MiB, including proxy rays. With analytic rays at 4096² and 2,048 MiB, a forced
  single tile fit with compute but took 14.0 s to render. Raster split it into four regions
  and took 10.9 s. Keep normal tiling. Both paths still exceeded the synthetic 256 MiB
  limit on a 1664² fixture after subdivision. The 1536² control passed on both paths.
- [x] **Start the first refinement round from zero.** Vulkan discovery and raycasting
  skip the initial clear and reads of a full-size color and ray-depth pair. With automatic
  residency on the M5 Pro, the maximum scratch bytes recorded at 4K paging events fell
  by 126.6 MiB on the 30 GiB volume and 253.1 MiB in the mixed scene. Later rounds still
  need both pairs. In opposite-order runs, the mixed PPLL scene reached full detail in
  48.8 → 47.1 ms at automatic residency and 125.0 → 120.2 ms at 2,048 MiB. Other cases
  varied within 2% in either direction. All 432 preview and refined frames and 678 paging
  records excluding timings matched. Whole-cache eviction continued during camera moves.
  In a 4K PPLL still at 2,048 MiB, the second tile retained 168 bricks previously restored
  from host memory, saving 42 MiB in both execution orders. The PNGs matched.
- [x] **Reduce repeated cache restores in mixed scenes.** A private 128 MiB per-channel
  image cache eliminated 3,979 host restores at 2,048 MiB in the camera test but saved
  none at 1,680 MiB. At 1,680 MiB it increased submissions from 148 to 238 across two
  4K captures of the 30 GiB volume. All images matched. Releasing completed image layers
  and weighted-average targets earlier saved no restores at 3,200 × 1,800 or 4K.
  On the M5 Pro, 11 subsequent 4K camera moves in `testscene1.scene` evicted 33 whole
  caches and restored 11,781 bricks at either cap. The 30 GiB volume evicted no whole
  caches but restored 66,109 and 64,104 bricks at 1,680 and 2,048 MiB respectively as
  individual slots turned over. Neither scene needed restores with automatic residency.
  With first-round initialization in the shaders, a private 128 MiB cache per channel at
  2,048 MiB eliminated all 11,781 restores in the mixed PPLL scene. Across both execution
  orders, mean time to full detail (run medians) fell from 116.2 to 55.0 ms. With
  weighted average it fell from 118.8 to 52.9 ms. At 1,680 MiB, weighted average still
  required 7,854 restores (100.6 → 84.3 ms). The same smaller cache slowed the 30 GiB
  volume at 2,048 MiB from 163.3 to 283.8 ms as paging rounds rose from 33 to 152.
  All 192 preview and refined frames matched their respective baselines.
  Keep the configured tiers as ceilings. Resize an evicted power-of-two cache using
  that channel’s peak request and distinct uploads. In opposite-order M5 Pro runs at
  4K, the mean of the two median times to full detail for 11 camera moves changed
  as follows. The timings include the preview and exclude Qt presentation.

  | Scene | Budget | Before | After | Host restores before → after |
  | --- | ---: | ---: | ---: | ---: |
  | Mixed PPLL | Automatic | 47.3 ms | 47.5 ms | 0 → 0 |
  | Mixed PPLL | 2,048 MiB | 116.8 ms | 55.6 ms | 11,781 → 1,785 |
  | Mixed PPLL | 1,680 MiB | 102.3 ms | 79.3 ms | 11,781 → 8,211 |
  | Mixed weighted average | 2,048 MiB | 114.0 ms | 57.2 ms | 11,781 → 1,071 |
  | Mixed weighted average | 1,680 MiB | 95.2 ms | 80.1 ms | 11,781 → 8,211 |
  | 30 GiB volume | Automatic | 81.4 ms | 81.4 ms | 0 → 0 |
  | 30 GiB volume | 2,048 MiB | 163.6 ms | 164.0 ms | 64,104 → 64,104 |
  | 30 GiB volume | 1,680 MiB | 199.9 ms | 199.0 ms | 66,109 → 66,109 |

  At 2,048 MiB the last nine PPLL moves needed no paging transfers. A separate zoom raised
  one channel’s demand from 357 to 1,156 bricks. It regained its original capacity
  once and kept it on return. The 30 GiB volume retained its paging schedule at all
  three budgets. Preview and full-detail images matched throughout.
- [x] **Reuse resident bricks on the first Vulkan MIP draw.** With two fills of
  demand, a sorted first window could evict bricks still needed by the second.
  On the M5 Pro, 11 warm 4K moves on the 30 GiB volume at 4,096 MiB needed
  38,080 → 19,046 uploads. At 2,048 MiB a closer view needed 22,151 → 11,257.
  Mean time from preview request to full offscreen readback across two opposite-order
  run medians fell from 131.0 to 111.4 ms and 121.1 to 112.7 ms respectively. Both
  views kept 22 refinement draws across the 11 moves. All 96 preview and full-detail
  comparisons matched. With four possible IDs per ray, a limit of eight draws kept
  the original order and nine allowed reuse. Both matched high-precision references.
  An oblique green slice fit at full resolution and matched on every camera return.
  The original view at 2,048 and 1,680 MiB spans more than two fills and keeps
  its existing schedule. An unrestricted trial added ten draws at 1,680 MiB and
  changed capped MIP frames, direct volume rendering and X-ray images. Keep those
  paths unchanged. OpenGL stops collecting at capacity and lacks the spare request
  group used to bound the remaining work.
- [x] **Wake tile workers on GPU completion.** Export tiles and interactive regions share one
  bounded wait for any submitted fence. In a private M5 Pro test, the median time for eight
  1,080-pixel tiles in a 4K capture of 69 meshes from `testsene7.scene` fell from 44.46 to
  37.88 ms with one engine in the pool and from 29.06 to 26.07 ms with two engines sharing
  the GPU. Both execution orders improved. All 68 captures matched direct rendering. These
  timings exclude PNG encoding. The ordinary single-device path bypasses the pool.
- [x] **Reduce state preparation on distinct GPUs.** In the 69-mesh regional probe on the
  Radeon Pro 5600M and UHD 630, publishing and applying object values took 89% of preparation.
  In opposite-order pairs, reusing field names within each traversal reduced median preparation
  from 4.14 to 2.42 ms with the Radeon on the left and from 4.20 to 2.45 ms on the right.
  Camera update through render return improved by 22% over 96 reversals in each order, even
  though the concurrent GPU batch took about 0.22 ms longer. Keep publishing current values,
  validating topology and waiting for both regions before reporting completion.

## 5. Profile other workloads before specializing

- [x] **Reject incomplete Vulkan geometry uploads.** On the M5 Pro, failing one required upload page
  previously produced a successful export with missing geometry. At 1280 × 720 the isolated mesh
  differed at 341,934 pixels. With failure injection, all five stills and the animation reported failure
  before saving the affected frame. Failing only a reservation preserved the images within one level.
  See `ZVulkanLinearScriptTest.RequiredGeometryUploadFailureAbortsRecording`.
- [x] **Keep mesh data and export detail consistent.** On the M5 Pro, the mesh-only view of
  `testsene7.scene` differed at 40,619 pixels between cold and warm 960 × 720 exports. Resolving all
  visible manifests before camera clipping and LOD selection made both match the warm reference.
  Full-scene stills matched the prior build for both APIs with one and four tiles. The mesh tests in
  `Z3DGeometryTest` cover required-fragment failure, retry, empty views, picking and in-place replacement.
  Replacing a 184-byte mesh beside a 132-byte mesh staged only the changed mesh.
- [x] **Reuse unchanged streamed mesh selections.** With identical bounds and LODs, all 124 frames
  matched a control that refreshed each selection, including split meshes and single-object edits.
  On the 34-frame zoom through 69 meshes, Vulkan geometry staging fell from 995 to 415 MB.
  Device-local copies rose from 11 to 68 MB as stable selections entered the static cache. Across
  four alternating pairs, median time in the rendering network summed over frames 1–33 fell from
  282 to 254 ms. GPU time alone was less conclusive.
- [x] **Profile partial mesh LOD changes.** On the M5 Pro, avoiding repeated white vertex colors
  reduced mesh uploads by about a quarter on all three zoom paths. Earlier promotion and caching
  individual submeshes did not consistently improve frame time. Grouping by source chunk helped
  close views but slowed the wider zoom. Keep the existing batch and cache policy for now.
- [x] **Preserve shared vertices when splitting indexed meshes.** On the M5 Pro, all six 4K
  mesh zoom frames matched on each backend. Across both execution orders, summed rendering time
  fell from 2.50 to 2.01 s on Vulkan and from 2.25 to 1.82 s on OpenGL. In the separate PPLL
  stress view, both builds varied only where differently colored fragments had identical depth.
- [x] **Compare mesh batch reuse with changing tile order.** On an 18-frame Vulkan zoom,
  retaining four versions per batch reduced rendering from 5.88 to 3.40 s. Completing each
  frame's tiles together took 2.47 s with identical images and required no history cache.
  Keep parallel frame assembly. Saving frames synchronously erased the wall-time gain.
- [x] **Reuse mesh LODs within mono animation frames.** On the M5 Pro, the six-frame 4K zoom
  rendered in 1.01 s versus 2.03 s on Vulkan and 0.69 s versus 1.77 s on OpenGL. Mixed scenes
  retain tile locality even when the image layer starts hidden. Test cancellation and retry with
  the mesh LOD export smoke tests in `Z3DGeometryTest`.
- [x] **Share export loads across mesh segments.** A six-frame 4K zoom through the 69 meshes
  from `testsene7.scene` required 2,169 fragments. Grouping them reduced 247 separate waits
  to 22. In one cold HTTP cache run per build on the M5 Pro, Vulkan preload time fell from
  193 to 37 seconds. Network conditions affect that comparison. With a warm cache and both
  execution orders, preload time fell from about 3.0 to 1.2 seconds on both APIs.
  Direct OpenGL conversion also cut the interval from render completion through tile save
  from 0.34 to 0.15 seconds across 48 tiles. Including assembly and PNG encoding, the warm
  export phase averaged 5.56 to 3.45 seconds on OpenGL and 5.62 to 3.77 seconds on Vulkan.
  All frames matched each backend's reference, including Vulkan at 1 and 2 GiB.
- [x] **Reuse unchanged mesh bytes across tiles.** The first-tile static promotion experiment
  cut rendering from 1.30 to 1.09 seconds but raised peak process footprint from 5.78 to
  6.68 GiB. Keeping the existing promotion schedule and skipping repeated packing on the
  same upload page avoided 2.46 GiB of CPU copies in the M5 Pro 4K mesh zoom. With automatic
  residency, four paired runs averaged 1.32 versus 1.06 seconds of rendering and 3.71 versus
  3.45 seconds for the export phase. Peak process footprint averaged 5.78 versus 5.80 GiB.
  At 1, 1.5 and 2 GiB, rendering fell by 18–22% in two pairs per budget. All ten pairs
  matched on images, page allocations, static copies and draw counts. A single-tile control
  reused no ranges but still rendered in 0.60 versus 0.69 seconds. The timings include the
  simpler packing loop and bulk index copies. Verify on discrete GPUs.
- [x] **Profile the later tiles of the two most detailed mesh views.** On the M5 Pro, the
  last seven tiles of each view were expensive even with no cuts. Omitting both hardware
  clip distances and their fragment fallback reduced the combined GPU batch time across
  those tiles from 259 to 118 ms in an isolated shader comparison. Drawing transformed
  meshes directly from a device-local upload page also avoided 2.81 GiB of static copies
  across the six-frame 4K zoom. In four pairs with warm inputs, median rendering for the
  14 tiles fell from 362 to 131 ms (OpenGL 169 ms). The entire export phase fell from
  3.63 to 3.18 seconds and peak process footprint from 5.79 to 4.78 GiB. The zoom also
  matched the previous build at 1, 1.5 and 2 GiB.
- [x] **Check host-only mesh uploads on a discrete GPU.** In the same 4K zoom on a
  Radeon Pro 5600M, six later tiles still read resized LODs from host memory. Finishing
  their static copies on the first tile reduced those six tiles from 1.15 to 0.12 s
  in two paired trials. Total staging stayed at 3.75 GB and the export phase fell
  from 13.30 to 12.42 s with identical pixels. Keep pacing under strict residency
  limits. At 1.5 GiB the same experiment increased staging from 4.88 to 5.59 GB.
- [x] **Keep depth initialization and shading consistent.** Removing clip outputs from
  the depth-only mesh vertex shader changed the result of dual depth peeling across all
  18 mixed-scene frames. Restoring the original initialization pair alone recovered the
  reference. The single-pass shortcut preserved all 18 frames at both automatic and
  768 MiB budgets. The experimental pair lost the only layer in
  `VulkanPeelsTransformedSlopingMesh`. Preserve exact depth comparisons.
- [x] **Preserve opaque mesh depth on Intel macOS.** With the unclipped shader pair,
  the UHD 630 passed the hardware depth tests but sampled zero depth at 18,752 of
  20,716 opaque pixels during composition. Keeping the clip-capable pair for normal
  mesh draws restored every covered depth. Retest `VulkanPeelsPastTransparentBackLayers`
  before enabling the shortcut again. The Radeon retains the unclipped path.
- [x] **Check mixed-scene overhead.** Six pairs of an 18-frame zoom through three meshes
  and 201 SWCs from `testscene2.scene` averaged 2.330 versus 2.347 seconds for the export phase.
  Repeating with the intermediate packing build in all six orders gave 2.336 seconds for the
  baseline and 2.330 seconds for the final build. The difference did not repeat. Every run
  matched on images, upload pages and 9,818 draws.
- [x] **Use each frame's backend for tile assembly.** A legacy OpenGL → Vulkan → OpenGL
  animation applied the last frame's readback orientation to the entire range, reversing
  rows inside every Vulkan tile. All three frames now match their single-backend references.
- [x] **Overlap direct animation rendering with PNG output.** On the M5 Pro, 24 frames
  of the three moving meshes at 1280 × 960 took 2.26 → 0.42 s on Vulkan and
  2.47 → 0.60 s on OpenGL. At 1024 × 768 with the default tile size the same
  comparison took 1.66 → 0.31 s and 1.80 → 0.41 s. Times average both run
  orders and include PNG writes, excluding video compression. All 192 PNG pairs
  matched. With performance collection disabled, Vulkan took 3.13 → 0.96 s
  with 201 SWCs added and OpenGL took 2.51 → 0.61 s for the meshes alone.
  The usual tiled 4K path already saves assembled frames in parallel.
- [x] **Protect static geometry updates under pressure.** At 2 GiB, acquiring an index buffer
  could evict its own unfinished mesh replacement. At 1.5 GiB, optional geometry could prevent
  the final copy from restoring scratch targets. All 42 frames matched across seven Vulkan
  residency budgets from 1 to 4 GiB after both fixes.
- [x] **Retire forwarded geometry in the consuming backend.** Recreating a renderer at
  the same address left the previous triangle or line visible in the compositor on both
  subsequent draws. The origin alone knew about destruction. The device now routes that
  notice to each consumer. See `VulkanForwardedGeometrySurvivesRendererAddressReuse`.
- [x] **Recycle persistent uniforms on geometry eviction.** On the M5 Pro each replacement
  previously stranded another 416 bytes per slot for a single transform and material.
  With 2,048 mesh materials, forced static eviction and line replacement, both slots stayed
  at 131,424 bytes across 792 submissions. The previous allocation pattern would have required
  33.14 MiB per slot. The fixed arena still has to hold the peak counts of both types.
  See `PersistentUniformsWaitForSlotReuse` and `VulkanForwardedGeometrySurvivesRendererAddressReuse`.
- [x] **Reuse completed Vulkan upload pages.** On the M5 Pro six-frame 4K mesh zoom,
  reusing a completed pool across idle slots reduced peak process memory from 7.55 to 5.90 GB
  and page allocations from 138 to 89. Both execution orders matched the reference images.
  Strict budgets already reclaim pages aggressively. All 42 frames across seven budgets matched.
  Keep overlapping submissions independent and cover cancellation, retry and recording failure.
- [x] **Stabilize stereo animation traversal.** Perspective convergence follows the camera
  target. Orthographic views use the current frustum. Both traversal orders matched for full
  and half side-by-side exports on OpenGL and Vulkan, including cancellation and retry.
  On the six-frame mesh zoom at 4K per eye, finishing each frame's tiles together reduced
  rendering time by 53% on Vulkan and 49% on OpenGL. Peak process memory rose by 0.14 and
  0.78 GB respectively. Keep the existing tile order for scenes with image layers.
- [x] **Reduce stereo frame assembly memory.** Reversing the OpenGL zoom reversed which traversal
  used more memory. The final mesh selection stays resident while frames are assembled in parallel.
  Pasting both eyes into one image saved 0.36–0.38 GB on the six-frame 4K-per-eye runs that
  finished at the most detailed view. Check full and half side-by-side against still exports.
- [x] **Include mesh detail visible to either eye.** Test a fragment outside the mono view
  along both edges. The export must fail if the fragment is missing and draw it in the
  appropriate eye after retry. Keep one parent fallback decision across both eyes.
- [x] **Check depth peeling convergence and submission cost.** A zero-alpha rear surface could
  hide interior layers on both backends. OpenGL also needed the previous peel's textures for image
  layers and an independent fullscreen blend. On the M5 Pro six passes per submission won on
  three multiscale mesh views but added redundant passes on the 15- and 32-layer controls.
  Keep the existing default.
- [x] **Measure presentation with matching geometry.** OpenGL previously omitted two translucent
  SWCs in `testscene2.scene`. After the peel fix, hiding either SWC changed both backends' output.
  On the M5 Pro at 1280 × 960, one run of 24 warm camera moves per backend gave median input
  to paint times of 96 ms on OpenGL and 65 ms on Vulkan. Qt took about 1 ms in each.
- [x] **Limit later Vulkan peels to unfinished pixels.** The convergence readback now gives
  conservative screen bounds. Keep the full viewport and use the same area for peeling and back
  blending. Even-sized chunks can shrink that area immediately because they finish on the same
  front attachment. If a pass limit ends on the other attachment, copy back just the active area.
  Odd-sized chunks still refresh both attachments before shrinking.
  At 1280 × 960 on the Radeon Pro 5600M, median input-to-paint time in `testscene2.scene` fell
  from 112 to 68 ms for rotation and from 102 to 60 ms for pan. OpenGL took 91 and 84 ms.
  All 51 captures matched each adapter's Vulkan reference on both Radeon and Intel UHD 630.
  Full-screen stacks left little to skip and changed capture time by at most 0.6 ms at 640 × 480.
- [x] **Repeat the geometry comparisons on Apple Silicon.** On the M5 Pro, the combined
  Vulkan updates cut median input-to-paint time in `testscene2.scene` from 73 to 48 ms
  for rotation and 72 to 48 ms for pan at 1280 × 960. All 153 paired camera captures
  matched across both run orders and the larger 1920 × 1440 check. Full-screen stacks
  showed little benefit. With 32 layers at 1280 × 960, capture took 107 ms, up from 105 ms.
  Region meshes with zero opacity now skip both pass selection and drawing on both APIs.
- [x] **Refresh geometry when only a global cut changes.** Repeated same-size captures
  could retain the previous planes on both APIs. Invalidate the geometry filter so it
  processes the new cut before recording a draw. The tiled sphere and cone tests cover
  switching cuts on an existing transparent object and restoring the original image.
- [x] **Measure separate clipped and unclipped sphere and cone programs.**
  On the Radeon Pro 5600M, a three-channel volume with two SWCs and puncta at 800 × 600
  went from 13.07 to 11.16 ms per frame with PPLL and from 13.50 to 12.13 ms with a slice.
  The earlier peeling change took the same cases from 35.03 to 23.61 ms and from 34.81 to
  24.79 ms. Each comparison uses warm renderer medians from opposite-order pairs.
  The 201-SWC peeling control on UHD 630 changed 40 pixels over three frames without the
  clip outputs. On the M5 Pro, enabling a cut that rejected no nodes changed up to
  187 PPLL pixels and 2,369 DDP pixels in an oblique view. Keeping the clip outputs
  cost about 1.7 ms per frame with PPLL and a slice on the M5 Pro.
- [x] **Test sphere centers and cone midpoints before projection.** All four vertices
  can reject the same quad without sending clip distances to the rasterizer. On the
  M5 Pro an alternate check after projection changed PPLL counts in 11 of 18 frames
  against the clip-distance reference. The early check preserved all 18 counts and
  all 18 peeling images. Tests include oblique views and a twelfth cut plane.
- [x] **Protect neighboring PPLL lists.** In the original M5 Pro build, separately
  compiled cone passes sometimes disagreed on coverage. A per-pixel comparison
  of reserved and written counts marked 39 pixels across 68 frames with SWCs, cuts,
  meshes and volume slices. A shared cone pipeline removed all 39 discrepancies.
  Count and store must still be checked independently of equal-depth color ordering.
  With the quad and list changes together, warm PPLL renderer medians fell from
  20.25 to 19.24 ms for 201 translucent SWCs and three meshes, and from 15.87
  to 14.85 ms for the 800 × 600 volume with SWCs, puncta and a slice. Both
  execution orders improved. These measurements include the per-pixel bounds checks.
  In four Qt drag replays per build at 840 × 632, median input-to-paint time fell
  from 49.6 to 42.4 ms for rotation and 69.9 to 64.5 ms for pan.
- [x] **Skip unused cone coefficients on misses.** For a positive quadratic
  coefficient the side test always runs, so a negative discriminant can reject the
  ray before computing the other two coefficients. On the M5 Pro at 3840 × 2160,
  mean renderer time in `testscene2.scene` went from 25.09 to 24.86 ms with Vulkan
  PPLL, a small difference within run variation. With all SWCs at half opacity
  it went from 35.04 to 34.37 ms. Weighted average on the original scene went from
  20.61 to 20.25 ms on Vulkan and 24.17 to 23.48 ms on OpenGL. Each comparison
  used four pairs of runs, two per order, with picking enabled and Qt presentation
  excluded. All 328 image pairs matched across pans, perspective orbits and
  orthographic orbits.
- [x] **Reuse PPLL counters after the scan.** Keeping offsets fixed saves the separate
  cursor buffer and clear. In the M5 Pro mesh scene at 1280 × 960 with 2×2 antialiasing,
  the estimated requirement fell from 401.13 to 382.38 MiB. A 392 MiB budget allowed one
  region instead of four. Both versions matched at the same subdivision. Changing
  subdivision alone shifted 14 pixels by one RGB level with unchanged alpha.
- [x] **Reuse completed Vulkan export targets.** At 1024 × 768 the previous frame's
  color and depth target kept another 9 MiB resident. With 32 layers and a 502 MiB
  test budget, each 12-frame run split all frames before counter reuse, six after
  counter reuse and none with both changes. Across both run orders, median warm
  rendering time summed over completed regions fell from 33.21 to 25.46 ms per
  frame. With automatic residency it was 14.34 and 14.16 ms. All 216 frames at
  automatic, 502 and 511 MiB budgets matched the reference. These are deliberately
  chosen subdivision thresholds. Retest on a discrete GPU before generalizing.
- [x] **Keep stationary mesh exports stable near the budget limit.** With 2×2
  antialiasing the output target is needed only after the larger image has been
  rendered. At 405 MiB the original six-frame animation alternated between one and
  four regions, changing 15 pixels by one level on every transition. With counter
  reuse alone the same alternation occurred at 392 MiB. Reclaiming the previous
  output under pressure kept all six frames identical at each of six budgets.
  The 383 MiB case stayed whole and 380 MiB still subdivided every frame.
- [x] **Reuse completed PPLL fragment storage under a strict budget.** Allocating
  the 446 MiB fragment buffer took about 11 ms per frame on the M5 Pro. Keeping
  one reclaimable buffer reduced warm rendering time for 32 layers from 25.67
  to 14.15 ms at 502 MiB and from 32.57 to 21.77 ms at 256 MiB with the same
  four regions per frame. At 1280 × 960 with 2×2 antialiasing the three-mesh
  scene went from 24.02 to 17.95 ms at 392 MiB and from 23.83 to 16.46 ms
  with camera changes at 512 MiB. Times average the two run medians in opposite
  orders, excluding the first two of 18 frames. All 252 paired outputs,
  fragment counts and retry counts matched, including automatic residency.
- [x] **Reduce dense mesh peeling cost.** Both backends skip lighting for fragments outside
  the two current color layers. Vulkan checks the remaining depth interval once per pixel
  in the back blend when a later draw or CPU readback needs it. On the M5 Pro at 1280 × 960,
  median capture time for 32 full-screen layers fell from 109 to 53 ms on Vulkan and
  105 to 50 ms on OpenGL. In `testscene2.scene` rotation and pan took 42 and 43 ms
  on Vulkan and 88 and 87 ms on OpenGL. All 204 paired camera images matched within
  their respective backends. Retest the counted path and compare on discrete GPUs.
- [x] **Bound image-only depth peeling.** With two translucent volumes at 1280 × 960, both
  backends needed one peel and no convergence wait. Separate M5 Pro runs cut OpenGL capture
  time by about 10% in both orders. Vulkan saved GPU work, but total times varied with run
  order. On a translucent 30 GiB volume with an opaque slice, Vulkan went from seven submissions
  to six and saved about 0.28 ms in peeling and blending. Total capture times varied on both APIs.
  Keep the existing geometry checks. Checking every fourth OpenGL peel helped 15
  layers but hurt 1 and 32. Skipping the Vulkan front copy and count dispatch on direct
  draws had little impact on the mixed SWC scene.
- [x] **Profile PPLL readback and reduce storage.** At 1920 × 1440 the median CPU prefix sum took
  7 µs on the M5 Pro. The wait included the preceding GPU work and supplied the exact allocation
  size. Keep that check. Removing record padding saved a quarter of fragment storage at full
  precision. The 32-layer stress scene needed fewer subdivisions under memory pressure.
- [x] **Separate picking from export rendering.** On the M5 Pro, changing only the first PPLL
  allocation shifted the next frame's output attachments into another memory block and changed
  picking time. The final copy was negligible. Dedicated scene and animation exports now skip
  picking on both backends. Desktop screenshots and interactive tiles retain it.
- [x] **Prepare SWC geometry on first use.** With 201 trees and three meshes in
  `testscene2.scene`, the initial capacity of SWC drawing vectors fell from 1,133 to
  346 MiB. Single-color endpoints shared one buffer, saving 69.25 MiB of Vulkan
  staging across drawing and picking. On the M5 Pro at 3840 × 2160, first-frame
  renderer medians fell from 383 to 224 ms with Vulkan PPLL and from 653 to 498 ms
  with OpenGL weighted average. Four pairs per backend alternated execution order,
  excluding scene loading and Qt presentation. With export picking disabled, first
  frames fell from 294 to 195 ms and from 534 to 434 ms respectively, excluding file
  encoding. Warm orbit times changed by less than 0.3 ms. All 112 eye images, 96
  resolved picking maps and 96 depth maps matched.
  The first switch of every tree to Line took longer (67 to 95 ms on Vulkan).
  Across the 24-frame mode and color sequence, total rendering time fell by 24%
  on Vulkan and 11% on OpenGL in two paired runs. After visiting every mode, the
  neuron-only scene retained 608 MiB of vector capacity.
- [x] **Draw spheres with instanced quads.** In `testscene2.scene` with 567,481
  nodes, SWC vector capacity fell from 346 to 221 MiB and first-frame Vulkan
  sphere staging fell from 195 to 43 MiB including picking. Over four paired
  runs on the M5 Pro at 3840 × 2160, median first-frame time fell from 215 to
  186 ms with Vulkan PPLL and from 475 to 455 ms with OpenGL Weighted Average.
  Steady camera movement stayed near 23 ms on both.
- [x] **Instance cones and smooth lines on both backends.** In the same scene
  with 567,280 edges, initial SWC vector capacity fell from 221 MiB with
  sphere instancing alone to 95 MiB with all three primitives instanced.
  Switching through every drawing mode left 193 MiB allocated, down from
  483 MiB. First-frame Vulkan cone staging including picking fell from 160 to
  35 MiB. In the gradient line scene, static line copies fell from 212 to
  48 MiB. In four paired 4K runs on the M5 Pro against the sphere-only build,
  median first-frame time for the mixed scene fell from 209 to 173 ms on
  Vulkan PPLL and from 490 to 456 ms on OpenGL Weighted Average. Steady
  rendering changed little. All 232 images and 216 depth and picking maps
  matched, including stereo, gradients, transparency and forced batch boundaries.
- [x] **Share the default sphere material.** With 567,481 SWC nodes, removing
  repeated material values saved 8.66 MiB of CPU storage on both backends.
  Vulkan also stopped staging zeros for picking. Initial sphere copies including
  picking fell from 43.30 to 25.98 MiB. All 256 eye images and 240 sets of raw
  picking colors, object IDs and depth buffers matched at 3840 × 2160.

  In four paired runs of `testscene2.scene` on the M5 Pro, median first-frame
  renderer time fell from 169.6 to 158.8 ms with Vulkan PPLL and from 444.1
  to 438.1 ms with OpenGL Weighted Average. Mean warm frame time changed from
  22.48 to 22.19 ms and 22.05 to 22.07 ms respectively. With the meshes removed
  and all SWCs opaque, Vulkan went from 13.79 to 13.24 ms. Measurements include
  picking and readback and exclude scene loading and Qt presentation.
- [x] **Instance ellipsoids on both backends.** With 96,000 synthetic
  anisotropic points at 3840 × 2160 on Apple M5 Pro, Vulkan staged 10.25 MiB
  for the first display and picking passes, down from 50.54 MiB. Over four
  paired runs, median first-frame time fell from 62.7 to 55.4 ms on Vulkan
  and from 54.4 to 45.4 ms on OpenGL. Mean warm rendering time changed
  from 7.43 to 7.29 ms and 10.63 to 10.59 ms respectively. These times
  include picking and readback, excluding scene loading and presentation.
  All 30 reference images, picking maps and depth buffers matched across
  opaque rendering, depth peeling and Vulkan PPLL. The separate size-edit
  test caught stale Vulkan axes on the second draw after enabling Use Same Size.
- [x] **Group Vulkan sphere and screen-aligned cone quads.** With the 201 SWCs
  from `testscene2.scene` visible and the meshes hidden at 1920 × 1080, four
  quads per instance reduced median warm GPU frame time on the Radeon Pro
  5600M from 5.72 to 3.50 ms. The two runs per layout used opposite mode
  orders and 72 measured camera frames per mode. Initial sphere and cone
  uploads grew from 26.01 to 26.12 MiB. A separate expanded-vertex experiment
  took 3.46 ms and 216.43 MiB. On Apple M5 Pro the mixed 1080p orbit's GPU
  median changed from 7.85 to 7.92 ms. Across four 4K scenes with picking,
  mean warm render times stayed within 0.5% over four paired runs. The new
  sphere and cone pipelines took 91 and 60 ms on first use under validation,
  then 4 and 4 ms in the next process. Keep the compact grouping for the
  Radeon benefit and measure cold shader compilation separately.
- [x] **Profile sphere and cone shading at 4K.** In 12 OpenGL picking passes
  on the M5 Pro, 20% of sphere quad samples and 14% of cone quad samples
  survived the analytic hit test with depth testing disabled. Moving cone
  slope calculation to the vertex shader gave no consistent frame savings.
  Keep the conservative bounds and the shared intersection math.

  An experimental fixed upper bound with a guard for each active light let
  the Vulkan compiler unroll the loop. Mean warm time fell 2.9% in the mixed
  scene and 0.3% with just its meshes. The 32 affected SPIR-V modules grew
  by 54% in total. Eight pixels across 112 frames changed by one level in
  one RGB channel. Picking and alpha matched. Using the same loop bound on
  OpenGL took 2% longer in the mixed scene. Keep the existing lighting loop.

  With the material change alone, the M5 Pro averaged 26.90 ms of Vulkan
  GPU time at 4K with all 201 trees at half opacity and three meshes visible.
  Across 44 warm frames, PPLL count took 6.29 ms, store 10.21 ms, scan
  1.28 ms, resolve 3.34 ms and picking 4.93 ms. Sum both transparency
  passes per frame since one tree draws on top. Without meshes, count
  and store still took 5.97 and 8.02 ms. Prioritize work shared by these
  passes and opaque drawing.
- [x] **Share single colors and whole-tree picking IDs across SWC spheres
  and cones.** In `testscene2.scene`, initial SWC vector capacity fell from
  86.57 to 51.94 MiB. After switching through gradients and node editing,
  retained capacity fell from 183.95 to 175.30 MiB. Initial Vulkan staging
  for display and picking colors alone fell from 34.63 MiB to 50.25 KiB.
  All 212 eye images and 200 sets of picking colors, IDs and depths matched.

  In four paired 4K runs on the M5 Pro, recoloring all 201 opaque trees on
  each frame of an orbit without meshes reduced mean warm renderer time from
  16.10 to 13.72 ms on Vulkan and 20.94 to 19.13 ms on OpenGL. Camera motion
  alone changed by less than 0.1 ms on either backend. With the three meshes,
  median first-frame time fell from 158.3 to 148.5 ms on Vulkan PPLL and
  434.3 to 420.3 ms on OpenGL Weighted Average. These times include picking
  and readback and exclude scene loading and Qt presentation.

  Keep the current vertex math. Reusing a sphere tangent saved only 0.03 ms
  of Vulkan GPU time on the opaque trees. Substituting the view rotation for
  the inverse transpose in the cone shader changed 21 of 24 images and all
  24 picking depth buffers across the tree and cylinder tests.
- [x] **Draw the shared stereo picking target once.** The right eye overwrote the
  left eye before any input could read it. With the cone change held fixed, mean
  3840 × 2160 per-eye stereo pair time on the M5 Pro fell from 49.27 to 42.53 ms
  in `testscene2.scene` with Vulkan PPLL and from 47.54 to 43.12 ms with OpenGL
  weighted average. With all SWCs at half opacity, Vulkan PPLL went from 68.50 to
  61.90 ms. Each comparison used four paired runs in balanced order without Qt
  presentation. Mono geometry means changed by less than 0.1 ms. Across 144 orbit
  views the combined changes preserved all 264 eye images and every picking ID
  and depth buffer. Clearing stale OpenGL handles on an empty pass cost 0.11 ms
  per 4K preview of the 30 GiB volume.

  A separate Vulkan cone picking specialization saved 0.25 ms of GPU time.
  Removing the meshes exposed 15 changed depth samples across 48 tree-only
  perspective views despite identical object IDs. Keep the shared intersection
  shader and compare both picking attachments when testing future variants.
- [x] **Compute PPLL list offsets on demand.** Adding the block prefix in
  store and resolve removes a full-screen compute pass. At 3840 × 2160 this
  avoids reading and rewriting 31.64 MiB of offsets per transparency group.
  The trade-off is extra reads from the host-visible block prefix array.
  Across four balanced pairs of 30-frame orbits on the M5 Pro, excluding
  the first two frames of each run, mean renderer time fell from 2.92 to
  2.54 ms for one translucent tree, 10.35 to 10.21 ms for three meshes and
  22.84 to 22.57 ms for the mixed scene. With 201 translucent trees it fell
  from 24.77 to 24.22 ms without meshes and 32.04 to 31.63 ms with meshes.
  Eleven overlapping meshes at 1920 × 1080 averaged 19.50 ms in both builds.
  Measurements include picking and readback and exclude Qt presentation.
  In two separate profiled runs per build with translucent trees and meshes,
  the removed pass took 0.60 ms per frame. Store rose from 10.08 to 10.29 ms.
  Total GPU time fell from 26.72 to 26.42 ms.

  Both push-descriptor and bindless resolve matched the prior build on all
  150 eye images, 138 sets of picking colors, IDs and depths, and 202 list
  totals per path. The comparison included stereo and 1921 × 1081 targets.
  Keep the shared cone hit calculation. Skipping normals and color interpolation
  during count gave no consistent frame savings across the two translucent
  tree scenes. Packing sphere and cone varyings also showed little benefit.
- [x] **Compare separate PPLL color, depth and sort arrays.** Keep the 24-byte
  records. On the M5 Pro, separating the arrays saved one 4-byte write per
  fragment with the same allocation. With 201 translucent SWCs and three meshes
  at 4K, 2×2 supersampling produced 80,687,171 fragments. In two opposite-order
  runs of 18 untiled frames, skipping the first two, mean warm GPU medians fell
  from 45.84 to 44.32 ms. Store fell from 21.72 to 21.27 ms and the batch
  containing resolve from 12.43 to 11.27 ms.

  With default tiling and profiling off, PNG exports took 3.65 → 3.63 s for
  16 frames at 4K and 5.11 → 5.04 s for eight at 8K. A six-frame 8K zoom
  through 69 translucent meshes took 8.46 → 8.52 s with a warm cache. Each
  comparison ran in both orders and all images matched. The small, inconsistent
  export gains do not justify changing the buffer layout.
- [x] **Write complete PPLL records and reduce local scan barriers.** Initializing
  the existing sort field completed each 24-byte write. Writing that field separately
  gave a similar speedup on the M5 Pro. The Sklansky scan uses eight barriers instead
  of eighteen with the same shared storage. In the mixed scene, the two local scans
  together fell from 0.54 to 0.38 ms per frame. A GPU check of 469 scan cases matched
  CPU offsets, block sums and cleared counters, including split dispatches.

  In four pairs of 36-frame runs at 1280 × 960, mean warm renderer medians fell
  from 8.31 to 7.19 ms for three meshes and from 24.17 to 22.57 ms with 201 SWCs.
  With profiling off, mean time for an eight-frame 4K mesh export fell from
  1.206 to 1.061 seconds across the two execution orders.
  The 22 camera views agreed on per-pixel counts and writes. With diagnostic
  ordering of equal depths all 22 images matched.

  The eight-layer case at 1024 × 768 remains variable. With default profiling,
  eight pairs of 96-frame exports averaged 5.13 and 5.30 ms per frame before
  and after the change. With profiling off, four pairs went from 4.89 to
  4.51 ms. At 1920 × 1440 both configurations improved. Retest the complete
  write and scan on discrete GPUs before generalizing the M5 Pro timings.
- [x] **Evaluate tighter sphere and cone bounds.** Keep the original outward
  rounding. Tightening lost samples near the eye and at extreme zoom. A
  guarded prototype passed the M5 Pro stress tests but relied on empirical
  precision limits. Vulkan PPLL export time changed by less than 1% at
  4K and 8K. Opaque OpenGL exports took about 1–2% longer.

  The improvement from 22.63 to 18.10 ms was an offscreen Vulkan measurement
  at 1280 × 960 with 2×2 supersampling. For interactive comparisons record
  the physical Qt canvas size, device pixel ratio, supersampling and
  input-to-paint latency on the target display.
- [x] **Skip whole SWCs outside guarded perspective tiles.** Reuse the
  endpoint and radius bounds for solid neurons. Keep near-plane crossings,
  selection and boxes on the ordinary draw path. With 201 SWCs and three
  meshes from `testscene2.scene`, draws per tile in each PPLL geometry pass
  fell from 405 to 126 at 4K and 39 at 8K on the M5 Pro. Fragment counts
  and alpha matched across all 272 tiles. Each API reproduced all
  eight opaque images. PPLL reproduced all eight with diagnostic ordering
  of equal-depth fragments. That experiment left production ordering unchanged.

  With 2×2 supersampling and profiling off, median PNG export time fell
  by 8.7% at 4K and 14.9% at 8K for Vulkan PPLL, and by 9.7% and 17.5%
  for opaque OpenGL. Each build ran in both orders with 16 frames at 4K
  and eight at 8K. Repeat runs brought OpenGL 4K to four runs per build.
- [x] **Skip individual streamed mesh fragments outside guarded tiles.**
  With 69 meshes from `testsene7.scene` on the M5 Pro, median export time
  for a six-frame opaque zoom fell 2.2% in Vulkan and 2.6% in OpenGL at
  4K, and 11.2% and 12.6% respectively at 8K. Transparent Vulkan PPLL
  took 10.0% less time at 4K. These are warm-cache PNG exports with
  2×2 supersampling and profiling off. Each build ran four times for
  opaque 4K and twice otherwise, alternating execution order.

  Both APIs matched the opaque references. PPLL matched alpha and fragment
  counts on every tile. Ordering equal-depth fragments by color in diagnostic
  builds reproduced all six images.
- [x] **Composite each volume once in OpenGL OIT.** A second copy in the
  Stay On Top pass could obscure both a foreground neuron and a neuron
  explicitly assigned to that pass. Group image layers with their own
  opaque slices as in Vulkan. With mixed volumes and neurons, enabling
  tile rejection preserved all 32 frames across OpenGL peeling, both
  weighted modes and Vulkan PPLL.
- [x] **Keep short PPLL sorts local.** In four alternating pairs of 36-frame
  exports at 1280 × 960 on the M5 Pro, mean warm renderer medians fell from
  8.94 to 8.24 ms for three meshes and from 24.52 to 24.06 ms with 201 SWCs.
  PNG export time fell about 1% on both scenes. At 1024 × 768, reversing
  32 layers gave the largest gain, from 41.71 to 17.75 ms. Lists of 33
  and 96 layers still used heapsort and retained all fragments.
  Identical input lists gave bitwise equal color and depth on 262,144 pixels.
  At the time, separate SWC renders varied at exact depth ties. Ordering those ties
  reproduced all 24 comparison frames. The tie correction shipped in `9bcbefb0`.

  Check short runs against ordinary exports. With verbose diagnostics, eight layers
  at 1024 × 768 slowed from 3.93 to 6.30 ms. Count and store also slowed and then
  recovered during a longer run with identical inputs. The cause remains open.
  Without verbose diagnostics, four pairs of 72-frame exports averaged 5.60
  versus 5.33 ms per frame with default profiling and 5.26 versus 5.12 ms with
  profiling off. At 1920 × 1440 the eight-layer case improved in all three setups.
- [x] **Isolate PPLL count variability.** The first count after a long break
  varied from about 6 to 15 ms. The submission's fence time tracked the change.
  Delaying frames without writing PNGs also reproduced slow counts. Overlapping
  PNG writes shortened the median gap between frames from 86–88 ms to 2 ms.
  Both 24-frame runs on the mixed scene then measured 5.7 ms for the main
  count and 10.9 ms for store. Fragment counts and alpha matched. Ordering
  exact depth ties in diagnostic copies reproduced all 24 PNGs. The specific
  hardware or scheduling mechanism remains open.
- [x] **Use compute discovery by default for paged volumes with GPU-unique compaction.**
  Set `--atlas_vk_compute_blockid_discovery=false` to compare raster discovery. Both paths share
  traversal and visit each output pixel. Compute marks the bitset directly and reuses list
  emission and CPU paging. Planar views, slices and the compaction benchmark retain raster targets.

  On the M5 Pro, the 50-frame 4K export in both orders averaged 2.40 seconds of GPU discovery
  and compaction with raster and 2.16 with compute. Rendering fell from 15.84 to 15.28 seconds
  with automatic residency and from 18.95 to 17.82 seconds at 1,680 MiB. A single untiled
  4K frame under that limit took 2.92 and 2.01 seconds respectively. The three-frame tiled
  memory check recorded 178 MiB less peak Vulkan scratch usage at both budgets. A separate
  replay attributed higher resident memory to clean pages mapped from the image region cache.

  All 920 sorted request lists, 788 paging records and 100 PNGs matched the raster reference.
  Each four-ID band agreed on whether it was empty. The compute shader in that experiment counted
  occupied workgroups. Camera motion, resizing, guarded traversal, proxy rays and recovery from
  cancellation before and after a page fill passed.
- [x] Keep raster coverage for slices and planar views while deferring texture preparation.
  Five M5 Pro captures including oblique slices and constrained paging matched exactly.
  Each saved two cold uploads. Full publication avoided a redundant table copy, while partial
  publication still needed one complete initial table. Compare whole-frame waits and bytes.
- [x] Skip clearing unused R8 cache slots on creation and after eviction. On the M5 Pro a cold
  slice with an 8 GiB cache rendered in 1.12 seconds versus 1.81 with clearing. With the 256 MiB
  cache the clear itself cost about 20 ms. Filling unused slots white left 17 volume, slice and
  planar captures unchanged. Verify restored bricks and padding on discrete GPUs.
- [x] **Use a single integer channel for Vulkan slice and planar discovery.** At 2560 × 1920 on
  the M5 Pro, peak scratch dropped from 131.25 to 75 MiB for a slice and from 187.5 to 131.25 MiB
  for a planar cut. All five readers passed the scalar collision test. The clipped planar and
  oblique slice controls matched all 12 sorted lists (4,052 IDs), output pixels and paging records.
  A single volume attachment still carries four IDs per pixel.
  Including the local read scheduling change, two opposite-order 50-frame 4K comparisons matched
  all 100 frames and 668 paging records. Average rendering time fell from 15.06 to 14.41 s.
- [x] **Skip the hidden volume preview raycast in blocking captures.** At 1280 × 960 the
  30 GiB overview kept all 169 depth planes in its preview. Shader counters recorded
  415 million samples there and 25 million during refinement. Zooming in brought both
  to 415 million. On the M5 Pro, two opposite-order 50-frame 4K comparisons per budget
  matched all 200 PNGs and 2,128 paging records. Mean rendering time fell from 21.31 to
  19.69 s with automatic residency and from 26.98 to 25.15 s at 1,680 MiB.
  Keep the interactive shader unchanged. Explicit texture LOD and groups of three or five
  samples gave no consistent improvement over the 7.54 ms median pan-to-paint time.
- [x] **Measure discovery during motion and repeated captures.**

  On the M5 Pro with automatic residency, warm 4K rendering fell from 109 to 78 ms for
  the 30 GiB volume and from 99 to 57 ms for `testscene1.scene` with PPLL. Each result
  averages two run medians in opposite orders, excluding initialization and encoding.
  All 48 PNGs matched their scene reference. At 4K in offscreen Qt, the mixed scene
  refined in 67 versus 62 ms. The single volume showed no consistent interactive gain.
  Both modes matched at every camera position after initial loading. The interactive
  raster path already uses fewer block-ID attachments than a blocking capture.

  In a separate 30 GiB trace, preparing raster compaction took 26.18 ms per warm 4K
  capture versus 0.04 ms with compute. With two equal tiles at 4096 × 2048, both took
  about 0.03 ms. At 4094 × 2048 the two tile widths alternated and preparation took
  31.36 versus 0.02 ms. All 60 PNGs matched within their layouts. These intervals
  include driver work before command recording.

  On the M5 Pro the new default matched the raster override in all 400 PNGs and
  2,912 paging records across eight paired 50-frame 4K exports. With automatic
  residency, discovery and compaction took less GPU time in all six pairs, averaging
  2.42 s with raster and 2.24 s with compute. Total rendering was mixed at 13.75
  versus 13.96 s. Two compute runs after dataset changes spent about 1.2 s longer
  filling pages. A separate raster warm-up reproduced the slower fill. The two
  subsequent pairs in opposite orders averaged 13.84 versus 13.63 s. At 1,680 MiB
  the two pairs averaged 16.77 versus 16.31 s. Strict budgets disable GPU timestamps.
- [x] **Separate first-load paging costs from discovery.** On the M5 Pro, changing
  volumes alone did not reproduce the delay. A cold copy of the 30 GiB NIM file
  reproduced it with unchanged requests. Waiting for decoded bricks accounted for
  1.13 s of the extra 1.16 s of page filling in a traced 50-frame 4K export.
  Upload time changed by 24 ms and host cache insertion by less than 1 ms.
- [x] **Reduce persistent cache lookup time during writes.** SQLite caches keep
  a separate hash index so misses avoid searching pages containing image data.
  Older caches rebuild on first use. In opposite-order M5 Pro Vulkan comparisons
  with fresh databases, 50-frame 4K rendering fell from 14.69 to 12.93 s with a cold
  source and from 13.45 to 11.58 s with a warm source. All 400 frames and 2,672
  paging records matched the reference. Each run decoded 17,313 source tiles.
  With a warm source, offscreen 4K refinement of `testscene6.scene` fell from
  2.20 to 1.93 s on Vulkan and 2.83 to 2.39 s on OpenGL. The final images matched
  within each backend. Preview times differed by less than 5 ms on average.
- [x] **Remember empty bricks across sessions.** In the M5 Pro 50-frame 4K animation,
  1,791 empty records added 35,820 payload bytes. Reopening a populated cache reduced
  source tile decodes from 6,305 to zero. With a cold source the prototype reduced
  rendering from 11.01 to 10.68 s. Warm-source gains varied with cache access updates.
  The Release build matched all 150 frames and 1,002 paging records across the
  initial cache rebuild and two repeat exports.
  In opposite-order offscreen 4K comparisons of `testscene6.scene` with populated
  caches and access-time updates suppressed, Vulkan refinement averaged 713 → 426 ms
  at the original display minimum. At a minimum of 120, 2,864 of 7,292 bricks were
  empty. Vulkan refinement took 1.05–1.67 s before and 0.36–0.42 s after the change.
  OpenGL averaged 1,479 → 717 ms. The final images matched within each backend.
- [x] **Compare source and converted bricks during display-range edits.** Private
  M5 Pro builds used a 6144 × 4608 × 64 crop of the microscopy pyramid with
  synthetic low bits, stored as unsigned 16-bit voxels. Only native pyramid
  levels were eligible for source caching. Keep display conversion before
  resampling on synthesized levels.

  Offscreen 4K runs in opposite orders used the live range control. Times
  below are mean refinement durations after preview. Vulkan started at
  0–65535 and OpenGL at 0–4095. Reopen tests used a closer view and a fully
  populated disk cache for 0–4095.

  | Measurement | Converted | Source | Both |
  | --- | ---: | ---: | ---: |
  | Vulkan, new range | 257 ms | 207 ms | 227 ms |
  | Vulkan, revisit | 163 ms | 220 ms | 174 ms |
  | OpenGL, new range | 622 ms | 520 ms | 550 ms |
  | OpenGL, revisit | 492 ms | 539 ms | 505 ms |
  | Vulkan, region images and host shadows after seven ranges | 6.36 GiB | 2.88 GiB | 8.28 GiB |
  | Vulkan, reopen saved range | 306 ms | 377 ms | 308 ms |
  | Vulkan, reopen at 64–2048 | 452 ms | 369 ms | 475 ms |
  | Region payload on disk before reopening | 119 MiB | 276 MiB | 395 MiB |

  With decoded tiles capped near 330 MiB, keeping both won when the region
  cache had room. Five Vulkan edits including previews averaged 3.12 / 1.28 /
  1.16 s in table order. Limiting the region cache to 2.4 GiB changed these
  to 3.13 / 1.25 / 2.35 s. Splitting the same combined budget equally between
  tiles and regions gave 1.63 / 1.48 / 1.47 s. All 599 preview and refined
  image pairs matched within each backend, view and range across the study.
  Keep converted entries by default.
- [x] **Reuse decoded data during range edits.** Share raw local previews within
  the region budget and copy cached tile spans directly where ordering permits.
  A separate bug left ordinary 8-bit previews at full range after a range edit.
  Apply the selected interval to each channel, including fully resident volumes.

  M5 Pro offscreen 3840 × 2160 runs used the live display control in opposite
  build orders. Means exclude the initial view and include returns to prior
  ranges. Time to full detail includes the preview. Each process started with
  an empty Atlas disk cache.

  | Dataset and backend | Preview before → after | Full detail before → after |
  | --- | ---: | ---: |
  | 16-bit fixture, Vulkan | 55 → 29 ms | 279 → 233 ms |
  | 12-bit fixture, OpenGL | 74 → 53 ms | 622 → 572 ms |
  | 30 GiB 8-bit volume, Vulkan | 65 → 51 ms | 686 → 524 ms |
  | 30 GiB 8-bit volume, OpenGL | 113 → 95 ms | 1,077 → 923 ms |

  All 42 paired full-detail images matched. Only the six previews with edited
  8-bit ranges changed. Both backends reproduced the original preview at 0–255.
  With all 22,464 fixture regions on disk, Vulkan made zero source reads.
  Preview time fell from 53 to 30 ms and refinement stayed near 172 ms.
  The preview gain largely disappeared under frequent memory eviction.
  All 100 paired 4K animation frames and 788 Vulkan paging records matched
  across automatic and 1,680 MiB residency.
- [x] **Measure how much work the region writer can persist during rapid edits.**
  Two runs per build on the 30 GiB volume left about 12,595 → 9,300 regions
  on disk after the four-view Vulkan sequence. Reopening those caches required
  11,999 → 13,858 tile decodes. A separate trace confirmed that the queue
  declined 5,601 → 7,989 writes at its byte limit. Replaying identical copies
  of each partial cache gave equal tile reads and reduced total rendering time
  from 2.25 to 1.99 s and from 2.63 to 2.20 s.
- [x] **Overlap region compression and ordered disk writes.** In two M5 Pro
  profiles, serialization took 57–59% of the combined encoding and SQLite
  time. Keep Zstd level 1 and the original queue byte limit. Compression runs
  ahead of the writer only after a region has reserved space.

  The 4K Vulkan sequence used the 30 GiB image at 0–255, 120–250, 4–128 and
  0–255. Each of two runs per build started with an empty Atlas cache and
  repeated the sequence in a fresh process. Times include previews and
  refinement, excluding application startup and image hashing.

  | Compression | Regions saved on first pass | First pass | Reopen, first view | Reopen, all four views |
  | --- | ---: | ---: | ---: | ---: |
  | On SQLite writer | 9,245 | 3.29 s | 1.08 s | 2.22 s |
  | One separate worker | 13,248 | 3.22 s | 0.92 s | 1.90 s |
  | Two separate workers | 14,570 | 3.30 s | 0.50 s | 1.80 s |

  With two workers the first two reopened views needed no source reads. The
  4–128 edit then decoded 11,999 tiles and took 0.92 s, up from 0.64 s with
  tiles already decoded by the first view. The whole reopen decoded 11,999
  tiles, down from 13,858. In isolated trials a third worker and changing
  SQLite page size added little. A prototype grouping up to 16 puts per
  transaction saved about 750 additional regions with two workers. Defer
  the extra ordering and rollback logic until a workload shows a clear benefit.

  OpenGL repeated the three-view 0–255, 120–250, 0–255 sequence twice per
  build. Reopen time fell from 2.95 to 2.34 s with two workers. Both APIs
  reproduced every preview and refined image. Both 50-frame 4K Vulkan exports
  matched the serial writer across automatic and 1,680 MiB residency, including
  all 788 paging records.

  The 16-bit fixture with synthetic low bits exposed a trade-off. Across four
  runs per configuration in opposite orders, the eight-view Vulkan sequence
  saved 7,581 / 9,079 / 10,355 regions on average in table order. First passes
  averaged 2.57 / 2.55 / 2.81 s, with the two-worker runs ranging from 2.52
  to 3.37 s. The first view on reopen improved from 602 to 446 ms with two
  workers, but all three configurations still decoded 1,632 source tiles.
  The full reopen averaged 2.25 / 2.28 / 2.33 s. Previews after the initial
  view stayed near 30 ms.

  Replaying copies of two partially populated 16-bit caches in both orders
  gave identical disk hits, source reads and Vulkan paging records within each pair.
  Four runs per configuration averaged 2.81 / 2.89 / 2.94 s. More cached
  regions alone do not explain the additional time.
- [x] **Check contention during active range edits.** On the M5 Pro, repeat
  runs with the same partial 16-bit cache and identical reads did not show
  a consistent two-worker penalty. With access-time updates due, the serial
  and parallel writers averaged 2.92 and 2.86 s. With updates suppressed
  they averaged 2.66 and 2.60 s. In separate instrumented runs, lowering
  encoder priority helped some sequences and hurt others. The SQLite writer
  sometimes waited about 100 ms for one low-priority encode. Keep normal
  scheduling and start the encoders on demand.

  A larger SQLite mapping gave mixed results. Moving timestamps to a separate
  table also failed to speed up stale hits (2.80 → 3.00 s). Keep the current
  schema, mapping window and eviction policy.

  A second 4K study isolated the writer before the preview change below.
  It used the same 30 GiB volume and a native 16-bit crop
  of the [DELiVR example dataset](https://doi.org/10.5281/zenodo.10892730)
  (Negwer, Al-Maskari and Kaltenecker, 2024, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)).
  The NIM pyramid preserved the original values of the central 4096 × 4096
  pixels in planes 346–369. Eight views covered six display ranges and two
  returns. Each process used the default cache settings.

  | Workload | Runs per writer | First pass | First view on reopen | Whole reopen |
  | --- | ---: | ---: | ---: | ---: |
  | 30 GiB Vulkan | 6 | 3.72 → 3.52 s | 882 → 498 ms | 2.14 → 1.81 s |
  | DELiVR Vulkan | 4 | 1.66 → 1.80 s | 292 → 270 ms | 1.54 → 1.53 s |
  | DELiVR OpenGL | 4 | 2.69 → 2.71 s | 417 → 357 ms | 2.52 → 2.47 s |

  Means compare the serial writer with two workers, including repeats after
  switching to on-demand thread creation. The first source read varied most.
  After the initial view, DELiVR Vulkan edits on the first pass averaged
  183 → 188 ms. Keep the two workers for faster reopens of large volumes.
  Individual edits and first passes can still cost more.
- [x] **Reuse downsampled previews of images loaded in RAM.** Resizing the
  DELiVR crop for each display-range edit took about 89 ms on the M5 Pro.
  Keeping the 12 MiB raw preview in the existing memory cache avoids this
  work until eviction. The first preview still costs about the same.

  | 3840 × 2160 | Preview per edit | Through full refinement per edit |
  | --- | ---: | ---: |
  | Vulkan | 104 → 16 ms | 184 → 96 ms |
  | OpenGL | 117 → 30 ms | 314 → 225 ms |

  Means cover 28 edits per build and backend in both execution orders,
  including reopens. Both builds used the same two-worker writer. All
  preview and refined image hashes matched, including returns to prior ranges.
- [x] **Group pending disk-cache access-time updates.** With the 30 GiB
  volume on the M5 Pro, a 3840 × 2160 still hit 8,146 cached regions and
  read no source tiles. Updating each timestamp in its own transaction
  slowed concurrent reads. Grouping adjacent hits reduced median render
  time while refreshing every region in all 16 runs.

  | Backend | Individual updates | Grouped updates |
  | --- | ---: | ---: |
  | Vulkan | 768 ms | 611 ms |
  | OpenGL | 1,274 ms | 1,148 ms |

  Four runs per build and backend used both execution orders and separate
  copies of the same aged cache. Times sum rendering passes and exclude
  startup and PNG encoding. These results apply when timestamps are due.
  With 6,110 hits and 2,036 misses, Vulkan went from 1,583 to 1,536 ms.
  Empty caches measured 1,812 → 1,835 ms. Suppressing updates in the
  fully cached control gave 561 → 551 ms. Neither control showed a clear
  benefit. All 18 paired stills, 100 animation frames and 844 Vulkan
  paging records matched across the study.

  Two baseline runs lost 15 and 1 inserts to transient SQLite writer
  contention. The grouped runs persisted all entries. Inserts still
  follow the same best-effort policy, so contention remains possible.
- [x] **Measure skipping resident bricks during global MIP.** An isolated M5 Pro Vulkan build
  measured each padded R8 brick after conversion. When the running peak exceeded that maximum
  by more than two intensity levels, it kept the ray steps and skipped texture lookups.
  This margin was experimental. The deep oblique view skipped 14% of lookups and reduced the
  raycasting batch from 27.88 to 25.22 ms. The overview skipped just 7 of 15 million.
  Two opposite-order 50-frame 4K comparisons per budget matched all 200 frames and 1,576
  paging records. Automatic residency saved 0.22 s of raycasting per export. At 1,680 MiB
  total rendering changed from 16.91 to 17.03 s. Keep the current sampler and page format.
- [x] **Reuse source maxima after reopening an image.** In two opposite-order M5 Pro runs
  per backend, a 27-frame sequence on the 30 GiB volume repeated range edits, camera returns
  and precision changes at 896 × 504. With all ranges cached, raising the minimum to 120
  avoided 329 source requests. That frame took 228 → 124 ms on Vulkan and 585 → 453 ms on
  OpenGL. Across the sequence, paging read about 24 MiB from the source instead of 240 MiB.
  Storing the maxima added 39,352 bytes across 4,919 entries. With only the initial range
  cached, the edit still needed 1,032 blocks and total source bytes varied. All 216 paired
  frames and their GPU upload totals matched.
- [x] **Share simultaneous local paging reads.** On the M5 Pro, the first range edit on
  the 30 GiB image decoded 2,181 tiles instead of 2,404–2,453. Time to full detail changed
  little on NIM. The multipage TIFF fixture reached full detail about 14% sooner on both
  backends. All 132 paired images matched across still views, edits, motion and interrupted
  refinement. Cancellation latency stayed similar. A 50-frame 4K export needed 17,313
  source tile reads, down from 19,336–19,697. File reads fell about 15%. Export time
  varied with run order. All 250 paired images matched across OpenGL and the automatic
  and 1,680 MiB Vulkan budgets. All 1,576 paired Vulkan paging records matched.
- [x] **Keep reads demand-driven.** Speculative reads would compete with visible bricks.
  Require evidence of idle bandwidth and protection against evicting demanded data before adding them.

## Backend comparisons

- [x] **Separate first-use compilation from warm drawing.** Sharing an in-memory pipeline cache
  across graphics and compute reduced MoltenVK library compilation calls from 55 to 23 on the M5 Pro
  three-volume scene. Warm render time changed little (1.83 → 1.82 s). Loading a saved cache avoided
  some translation but still required Metal library compilation. With fresh shader entry names, serial
  graphics pipeline creation took about 1.32 s with or without a cache. Keep persistence out for now.
- [x] **Check whether compiling volume pipelines concurrently helps repeated rendering.** In an
  isolated M5 Pro build, overlapping block-ID and raycaster compilation with separate driver calls
  cut first render from 1.88 to 1.61 s for direct volume rendering and 3.19 to 2.96 s for three
  volumes with fresh shader entry names. Repeating those names in new processes showed no consistent
  benefit. Keep serial creation. A separate worker-cache merge experiment crashed during cache
  destruction on MoltenVK 1.4.2.
- [x] **Isolate neuron rendering differences.** With antialiasing off, one SWC covered the same
  2,470 pixels with and without two offscreen objects. Swapping only the projection depth coefficients
  reproduced the opposite image exactly on each API. Widening the range increased the number of
  pixels differing by more than eight RGB levels between APIs from 4 to 85. All 85 rays had two
  modeled surfaces within two depth increments. Coverage differences are separate.
- [x] **Improve perspective depth precision for SWCs.** On the M5 Pro, a 20-frame orbit around
  201 SWCs at 960 × 720 without antialiasing had 7,402 opaque pixel disagreements above 128 RGB
  levels. The integrated near-plane adjustment reduced this to 1,023 and preserved each backend’s
  alpha. On those original outliers, agreement with the modeled front color within two levels rose
  from 4,361 to 7,040 on OpenGL and from 2,841 to 6,974 on Vulkan. Four-tile outputs matched
  single-tile rendering. Reusing unchanged group depths cut measured clipping work across load and
  export from 287 to 44 ms. The median query during camera motion took 0.31 ms.
- [x] **Protect both eyes and picking.** A center-only prototype lost foreground in all 26 stereo
  poses selected for risk. The shared stereo envelope preserved coverage and reduced large
  disagreements from 18,228 to 6,796. The picking check exposed an OpenGL row offset in direct
  object, depth and neighborhood reads. Both APIs now pass the same surface-depth regression.
- [x] **Check continuous SWC navigation and editing.** With 201 trees at 1280 × 960 and input about
  every 16 ms on M5 Pro, Qt painted 348 → 349 of 352 positions during motion on OpenGL and
  339 → 339 on Vulkan with near-plane tightening enabled. Median input-to-paint time rose by
  0.34 and 0.42 ms respectively. Moving a node 64 times, undoing, redoing and returning the tree
  transform reproduced the settled images on both APIs.
- [x] **Separate drag distance from depth rounding.** A pan and subsequent zoom changed coverage
  at 1,823 pixel positions on OpenGL and 1,610 on Vulkan when toggling the depth adjustment.
  Converting the screen delta directly eliminated those differences. The SWC regressions also
  cover contracted coordinate axes, stale clicks after tree edits and unsaved nodes sharing an ID.
- [x] **Inspect the remaining junctions.** Of the 1,023 large disagreements, 849 matched the
  predicted colors of a cone and its endpoint sphere. Isolated GPU passes found both shapes on
  both APIs at 846 of these pixels. At 696, just one API produced a depth tie. The sphere won
  every tie. Keep the depth test and draw order. Three OpenGL samples missed an end cap.
- [x] **Keep the existing SWC highlights.** Node spheres ignore the object's specular color
  and shininess. Sharing the cone material reduced large disagreements from 1,023 to 222
  but changed over eight RGB levels at about 12% of opaque pixels on each API. Such an
  appearance change needs an explicit lighting decision.
- [x] **Batch clipping requests during animation export.** Updating 201 SWC transforms triggered
  402 clipping resets per step in the M5 Pro probe. Resolving the final bounds once preserved the
  near plane. Both APIs reproduced all exported frames with animated transforms, visibility,
  field of view and camera pose.
- [x] **Apply queued animation tracks together.** With 201 SWCs at 1280 × 960 on the M5 Pro,
  reducing 403 clipping resets to one preserved all 34 captures. Median input-to-paint time for
  16 settled seeks fell from 49 to 28 ms on Vulkan and 50 to 31 ms on OpenGL. In a separate
  16 ms cadence test, Qt painted all 96 requested poses per API, including runs requesting
  cancellation. With per-track dispatch, Qt painted 49 times on Vulkan and 14 on OpenGL.
  One Vulkan render began before the last track finished and matched neither adjacent pose.
  Back-to-back seeks still evaluate every pose even when only the final one paints.

### Native 4K comparison after refinement scratch reduction

On the M5 Pro at `6bbdad68`, the table shows median / p95 milliseconds to a complete frame
including readback, with automatic memory budgets and no supersampling. Each row uses 32 warm
camera moves over two opposite backend orders. Repeated poses matched within each backend.
The first four rows use weighted average on both APIs. The last two compare OpenGL dual depth
peeling with Vulkan PPLL.

| Workload | OpenGL | Vulkan |
| --- | ---: | ---: |
| 30 GiB paged MIP | 92.5 / 105.5 | 70.5 / 72.0 |
| Three-channel image fitting on the GPU | 36.0 / 36.6 | 31.4 / 31.8 |
| Three paged MIPs with geometry | 93.0 / 95.1 | 33.2 / 38.3 |
| 201 neuron trees and three meshes | 31.3 / 45.6 | 29.7 / 40.2 |
| Mixed MIPs and geometry, exact transparency | 104.7 / 106.6 | 37.0 / 43.4 |
| Trees and meshes, exact transparency | 108.9 / 128.1 | 33.9 / 43.0 |

- On a 3840 × 2160 Qt canvas at 2× device pixel ratio, median paint rates during four
  drags of the 30 GiB volume were 30.2 vs 36.3 changed frames/s. Median time from release to
  the last changed paint was 142 vs 49 ms. These are Qt paint completions, before display scanout.
  Two 50-frame 4K PNG exports took 23.65 and 22.06 s on OpenGL, 17.22 and 17.30 s on Vulkan.
  Each backend repeated all frames exactly. Every cross-API difference above one level involved
  a colored pixel in at least one image.
- [x] **Share point picking during input dispatch.** In the tree scene, one press triggered 201
  synchronous Vulkan color reads at the same pixel. Reusing the color reduced that to one.
  Over four drags per version in opposite orders, median press-to-first-changed-paint time
  fell from 109 to 76 ms with PPLL and 102 to 69 ms with weighted average. OpenGL showed
  no clear timing change. The final camera positions matched.
- [x] **Restore cuts independently of mesh arrival order.** With 69 streamed meshes from
  `testsene7.scene`, empty and warm HTTP caches yielded 204 different local cut settings
  and 61 coverage differences. Both APIs now restore all 207 saved spans and reproduce
  their respective 4K images across load orders. Reapplying the saved cuts after loading
  changed no pixels. Coverage agrees across APIs.
- [x] **Separate depth precision from transparency in mixed geometry.** At one shifted pose
  in the tree scene, 24,351 pixels differed by more than eight RGB levels across APIs
  with weighted average. Just 29 exceeded that threshold between Vulkan DDP and PPLL.
  Rendering the trees alone with the mixed scene's near and far planes reproduced 24,346
  of those 24,351 differences. The normal tree-only depth range gave 868 differences.
- [x] **Constrain the tree near plane with static mesh bounds.** A diagnostic build that set
  both planes from the trees alone lost mesh coverage at over 4.7 million pixels. Keeping the
  scene far plane and bounding complete triangles reduced cross-API differences above eight RGB
  levels over nine 4K views of `testscene2.scene` from 219,310 to 8,231 with weighted average
  and from 219,727 to 8,247 with OpenGL peeling versus Vulkan PPLL. All 32 return images
  matched their first visits. Rendering the meshes alone with both ranges gave 18 identical
  image pairs. Eight additional orbit views preserved alpha on both APIs.
  On the M5 Pro the mesh bounds added 0.16 ms per camera move and occupied an estimated 2.2 MiB.
  Across opposite run orders, Vulkan PPLL took 22.56 → 22.59 ms per frame including readback.
  OpenGL peeling took 98.85 → 104.40 ms. Changing just the near plane in one executable
  reproduced the increase from 642 to 682 peeling passes across 34 frames.

### Native 4K direct volume rendering and slices

On the M5 Pro, median / p95 milliseconds to the completed frame including readback over 32 warm
camera moves per backend, in opposite orders. Weighted average, transparent background, no AA or
overlays. The 30 GiB NIM close-ups used full resolution at one fifth of the original camera
distance. The overview had Full Resolution Rendering off. The resident image was the first LSM
in `testscene4.scene`. Times exclude initialization, disk output and Qt presentation.

| Workload | OpenGL | Vulkan |
| --- | ---: | ---: |
| Resident DVR | 44.4 / 45.4 | 40.3 / 41.0 |
| Resident Z slice | 7.8 / 9.1 | 2.5 / 5.0 |
| Overview DVR | 46.9 / 47.8 | 42.6 / 43.7 |
| Overview Z slice | 6.4 / 8.5 | 2.0 / 4.8 |
| Paged DVR close-up | 253.6 / 322.2 | 255.3 / 261.0 |
| Paged Z slice | 26.1 / 35.0 | 6.5 / 12.2 |
| Paged oblique slice | 25.1 / 36.4 | 6.9 / 11.5 |
| Paged DVR with green Z slice | 258.6 / 289.0 | 265.0 / 268.8 |

The paged DVR preview took 52.6 vs 47.0 ms. Returning to poses with all bricks mapped took
243.0 vs 251.0 ms through completion. Both APIs read the same total number of bricks for each
workload. Oblique slice demand differed by one brick at one pose. No capacity fallback occurred.

All 256 camera returns and 272 repeat comparisons matched within each API. Across APIs the largest
RGB difference was two levels. Four black pixels on the overview slice had different coverage.
Their centers were within 0.00031 pixel of the projected right edge in a double-precision model.
Every other alpha difference was at most one level.

An isolated Vulkan test accumulated premultiplied DVR color inside each ray pass to avoid repeated
division. Across opposite orders the close-up median went from 257.5 to 259.2 ms, and the mixed
slice from 266.8 to 264.3 ms. Both other DVR medians moved by less than 0.1 ms. Some RGB values
changed by one level. Keep the existing shaders.

### Sustained navigation at native 4K

On the M5 Pro, a diagnostic Release build drove a 1920 × 1080 Qt canvas at 2× scale with
antialiasing off. Each run sent 60 moves or key presses over about one second, reversing
direction halfway. Before aligning keyboard and mouse cancellation, medians covered a pan,
rotation and keyboard pan in both execution orders. Paints/s counts new pixmaps during input.
Final paint measures time from release until Qt painted the settled image. The offscreen
canvas excludes desktop composition and display scanout.

| Workload | OpenGL paints/s | Vulkan paints/s | OpenGL final paint (ms) | Vulkan final paint (ms) |
| --- | ---: | ---: | ---: | ---: |
| Paged MIP | 26.0 | 31.1 | 262 | 142 |
| Paged DVR | 18.0 | 20.1 | 267 | 129 |
| Paged Z slice | 56.1 | 58.0 | 110 | 23 |
| Trees and meshes, weighted average | 29.5 | 55.3 | 22 | 18 |
| Trees and meshes, OpenGL DDP vs Vulkan PPLL | 8.0 | 34.5 | 155 | 14 |

The 30 GiB volume used 7% of the original camera distance for MIP and 20% for DVR and
slice 84. Geometry used `testscene2.scene`. The final row changes both API and transparency
method. A faster median does not guarantee shorter gaps throughout a gesture. The longest
MIP gap was 67 ms on OpenGL and 81 ms on Vulkan during keyboard input.

Moving 40 logical pixels and releasing at 60 previously stopped at 40 on both APIs.
Applying the remaining delta matched a separate move to 60 in all 12 pan, rotation and roll
comparisons across the volume and geometry scenes. All 60 sustained gestures retained their
original camera pose and final image within each backend.

During keyboard pans, each key repeat could cancel a moving preview immediately. Reusing
the mouse motion policy cut cancellations from 98 to zero over four Vulkan PPLL gestures
in opposite orders. Median paints/s rose from 27.5 to 38.0. Median time to the first paint
fell from 63 to 48 ms and release to final paint rose from 16 to 21 ms. The paging and
OpenGL controls showed little change in paint rate. All 20 paired keyboard gestures matched
in final pose and image. These figures exclude an earlier PPLL pair that overlapped GPU tests.

### Qt presentation during 4K camera motion

On the M5 Pro, four paired runs in both orders used a native 3840 × 2160 canvas
at 2× display scale. Each run panned at 16 and 8 ms input intervals. Times are
the median of run medians in ms from renderer publication to the end of Qt paint.
They exclude rendering and display scanout. The volume was the three-channel
LSM from `testscene4.scene`. Geometry used `testscene2.scene` with PPLL on Vulkan
and weighted average on OpenGL. Compare within each row.

| Workload | Fresh image | Reuse unshared image |
| --- | ---: | ---: |
| Vulkan MIP | 5.54 | 3.86 |
| Vulkan geometry | 5.00 | 3.13 |
| OpenGL MIP | 5.22 | 3.21 |
| OpenGL geometry | 4.57 | 2.53 |

All 48 paired settled images matched. Presentation latency fell in all 16
pairs. Paint rates during motion changed little. First-frame results were mixed
on OpenGL. Keep Qt's opacity detection because skipping it made opaque geometry
more expensive to paint.

### Stereo refinement and capture

On the M5 Pro, switching from mono to full side-by-side and back at 960 × 540 per eye
left the right eye in the mono output of `testscene2.scene`. Revalidating shared outputs
reduced the changed pixel count from 286,963 on OpenGL and 287,038 on Vulkan to zero.
Filtering each eye separately for half-width exports changed only the four columns at the join.

Interleaving previews and refinement of the 30 GiB volume crashed OpenGL and gave both
Vulkan eyes the right eye's MIP. Blocking captures completed each eye separately. With
independent ray inputs and layer lifetimes, all 28 refined eye images matched those captures
within each API across MIP, MIP with a slice, DVR, slice only and preview rendering.

The Release engine rendered 3840 × 2160 per eye with antialiasing off and picking enabled.
Times include both eye readbacks and exclude Qt painting and file assembly. Each median
covers eight camera changes across opposite run orders, excluding the initial pose of each
run. All 160 repeat eye hashes matched within each configuration and pose.

| Workload | OpenGL preview / complete (ms) | Vulkan preview / complete (ms) |
| --- | ---: | ---: |
| Paged MIP | 80.1 / 376.0 | 68.8 / 356.4 |
| Paged MIP with Z slice 84 | 82.6 / 393.0 | 69.8 / 373.0 |
| Paged DVR | 114.5 / 484.5 | 102.8 / 506.6 |
| Trees and meshes, weighted average | 56.6 / 56.6 | 50.2 / 50.2 |
| Trees and meshes, OpenGL DDP vs Vulkan PPLL | 224.2 / 224.2 | 58.1 / 58.1 |

The volume used 20% of the original camera distance in `testscene6.scene`. At the same
4K resolution in mono, DVR took 61.7 / 252.9 ms on OpenGL and 56.2 / 257.7 ms on Vulkan.
Vulkan GPU times for block discovery and the DVR raycasting batch went from 30.1 and
165.1 ms in mono to 60.2 and 330.6 ms for the pair. These measurements precede the
DVR changes below.

At 1280 × 960 per eye, Vulkan MIP and PPLL geometry matched automatic budgeting at
1,680 and 3,072 MiB. The mixed scene also matched at 3,072 MiB. At 1,680 MiB the slice
needed 1,044 and 1,045 bricks for 1,024 slots. Interactive fallback affected the bottom
nine rows. All five captures matched automatic budgeting with the same subdivisions.

### Overlap paged DVR texture lookups

The volume sample feeds a second texture lookup for color and opacity. Hardware-filtered
DVR now fetches one voxel ahead within each resident brick. This preserves the original
compositing order, sample positions and first-hit depth. Explicit interpolation showed
no consistent benefit and keeps the original order of operations.

The M5 Pro ran the same 30 GiB volume at 3840 × 2160 per eye, antialiasing off. Each
median covers eight returns to already visited camera poses across opposite execution
orders. Completion includes preview, refinement and readback. OpenGL draw queries ran
separately. The Vulkan batch includes raycasting, copying and merging the layers.

| Workload | GPU before / after (ms) | Completion before / after (ms) |
| --- | ---: | ---: |
| OpenGL DVR | 110.7 / 91.2 | 249.6 / 230.9 |
| Vulkan DVR | 165.1 / 130.4 | 257.9 / 223.1 |
| Vulkan DVR with slice 84 | 169.8 / 133.4 | 270.8 / 233.3 |
| Vulkan DVR with colored transfer function, stereo pair | 338.5 / 267.9 | 518.6 / 449.2 |
| Vulkan DVR at 7% camera distance | 107.1 / 98.9 | 195.0 / 187.8 |
| Vulkan high-precision DVR | 280.4 / 278.3 | 373.1 / 371.0 |
| Vulkan MIP | 109.5 / 110.3 | 185.7 / 186.5 |

All 120 paired image hashes and 108 Vulkan paging records matched, including the
separate OpenGL timer runs and a transfer function with a wide transparent range.
One baseline run of the latter slowed down, so it is excluded from the timing table.
The endpoint regression covers a ray whose only contributing sample is in its last brick.

The rebuilt engine matched 138 reference images and 114 Vulkan paging records. Direct 4K
exports matched the corresponding OpenGL and Vulkan engine images, with at most one level
of difference between APIs. Repeating the original stereo DVR workload in opposite orders
gave preview / completion medians of 115.5 / 445.6 ms on OpenGL and 103.0 / 442.3 ms on
Vulkan. Treat stereo completion as comparable on this machine.

### Sparse remote data and clipping at native 4K

On the M5 Pro, a diagnostic Release build ran the interactive renderer at 3840 × 2160 with
antialiasing off and picking enabled. Each row shows median / p95 milliseconds from camera
change through refinement and readback over 32 moves in opposite backend orders. Timings
exclude Qt painting, image comparison and disk output. Peak process footprint comes from
macOS `time -l` and includes initialization. The first three rows used weighted average.

| Workload | OpenGL (ms) | Vulkan (ms) | Peak MiB, OpenGL / Vulkan |
| --- | ---: | ---: | ---: |
| Sparse MIP, empty disk cache at launch | 123.1 / 127.0 | 87.4 / 91.1 | 2525 / 2556 |
| Sparse MIP, reopened with disk cache | 122.7 / 126.9 | 86.3 / 90.5 | 2503 / 2532 |
| Clipped MIPs with geometry | 89.4 / 93.8 | 26.3 / 32.2 | 10329 / 10568 |
| Clipped MIPs with geometry, OpenGL DDP vs Vulkan PPLL | 98.1 / 102.6 | 30.0 / 44.0 | 10548 / 10239 |

- A loopback server served a sparse 4096 × 256 × 128 Neuroglancer image and an XY-reduced
  preview. Each cold run made 37 requests for 30 MiB plus metadata. Reopening made none.
  From engine setup through the first completed view, cold times were 905–929 ms on OpenGL
  and 247 ms on Vulkan. The driver shader caches were already warm. Both APIs resolved 169
  bricks over 17 views, found 113 empty and uploaded 56. Vulkan waited 2.5–2.7 ms total for
  17 compact block-ID readbacks. All 68 cold/reopened image pairs matched. Across eight poses
  the largest RGB difference between APIs was one level, with identical alpha.
- In `testscene1.scene`, normalized XYZ cuts kept 20–80%, 12–90% and 13–91% of the bounds.
  Each API uploaded 493 bricks. The 51 Vulkan block-ID waits took 10.1–12.7 ms total per run.
  Across eight poses per method, 64 of 66,355,200 pixels differed by more than one level,
  including one coverage difference at a geometry edge. All 64 differences reproduced with
  the images hidden. Hiding the geometry reduced the maximum difference to one level.
  All 136 frame pairs across the two execution orders matched within each configuration.

### First preview after opening a scene

On the M5 Pro, two runs per build in opposing orders measured the time from engine setup
to the first ready 3840 × 2160 buffer, then to full refinement. Times include scene loading
and exclude Qt presentation. Each process reopened a populated Atlas disk cache. The
Bio-Formats bridge was started on demand unless marked prewarmed.

| Scene and backend | First preview, before → after (ms) | Full detail, before → after (ms) |
| --- | ---: | ---: |
| `testscene1.scene`, Vulkan | 1,951 → 426 | 2,003 → 601 |
| `testscene1.scene`, OpenGL | 2,604 → 1,028 | 2,704 → 1,311 |
| `testscene1.scene`, Vulkan, prewarmed | 1,576 → 442 | 1,636 → 623 |
| `testscene6.scene`, Vulkan, prewarmed | 1,250 → 385 | 1,775 → 739 |

Opening native images accounted for most of the gain. With only the reader changes,
the mixed scene took 553 ms to first preview on Vulkan. Separating histogram updates
removed three cancellations. Previously some layers refined during those retries.
The new first preview matched the return preview in all eight scene/backend checks.
All 24 refined frames and 100 4K animation frames matched the earlier build within
each backend.

For the mixed Vulkan scene the first view used 383 MiB more peak process memory.
After eight camera moves the peak difference was 130 MiB and both scratch pools
reached 1,709 MiB. The 30 GiB volume showed no comparable increase. All six
before/after checks at fixed budgets of 1,680 or 3,072 MiB matched at full detail.
Changing from automatic to either budget switched the mixed scene from an irregular
to a power-of-two cache. On both builds 1,617 pixels changed at 4K, nine by more
than one level. High precision produced identical output across budgets in the new build.

### Reuse resize work across preview planes

For the first 4K view with an empty Atlas disk cache, the mixed scene assembled its
overview in 128 ms and resized 297 XY planes in 406 ms. Sharing filter weights and
reusing the X-pass buffer brought the resize to 184 ms. The overview level, cubic
filter and per-pixel accumulation order stayed the same.

Median times on the M5 Pro in opposite execution orders, from the first render request
after scene loading. Each Vulkan configuration ran four times and OpenGL twice.

| Scene and backend | First preview, before → after (ms) | Full detail, before → after (ms) |
| --- | ---: | ---: |
| `testscene1.scene`, Vulkan | 751 → 529 | 1,023 → 793 |
| `testscene1.scene`, OpenGL | 735 → 502 | 1,107 → 885 |
| `testscene6.scene`, Vulkan | 183 → 135 | 1,764 → 1,699 |

Reopening a cached preview bypasses resizing. All 20 cache builds produced identical
preview data within each workload. The 40 initial and reopened renders formed 20
before/after pairs. All pairs matched at both preview and full resolution.

### Share full-range 8-bit channels

Three views of the same paged image in `testscene1.scene` made nine copies of
512 × 512 × 99 bytes each. Sharing the cached preview removed 222.75 MiB of
copies. Peak process memory fell by 223 MiB on Vulkan and 222 MiB on OpenGL.
On a single resident image from `testscene4.scene`, peak memory barely changed.

Median time from the first render request to a 4K preview after scene loading on
the M5 Pro, with a warm disk cache and four runs per build in alternating orders.
The resident image reached full detail on the first render.

| Workload | Vulkan, before → after (ms) | OpenGL, before → after (ms) |
| --- | ---: | ---: |
| Mixed paged scene | 247 → 234 | 258 → 241 |
| Resident image | 127 → 104 | 227 → 203 |

### Keep unchanged local channels resident during range edits

The M5 Pro comparison used one three-channel image from `testscene1.scene` with
all channels visible, a copy scaled by 16 into a 12-bit range in a 16-bit
container, and a resident LSM from `testscene4.scene`. The copy exercises
conversion using the same source intensities. Times are medians to full detail
at 4K after editing the first channel, with four warm runs per build in opposite
orders.

| Workload | Vulkan, before → after (ms) | OpenGL, before → after (ms) |
| --- | ---: | ---: |
| Paged 8-bit | 84.8 → 64.7 | 335.6 → 198.9 |
| Paged 12-bit fixture | 101.2 → 57.8 | 361.0 → 196.1 |
| Resident 8-bit | 97.2 → 87.7 | 237.0 → 140.4 |

Both paged cases uploaded 313 bricks instead of 1,027 on the first edit.
Restoring the range while hidden saved another 714 uploads. Each change avoided
178.5 MiB of voxel transfers. Across the eight-state sequence, OpenGL peak process
memory rose by 40 and 31 MiB respectively. Vulkan peaks were flat or lower.
In a longer OpenGL check on the 12-bit fixture, sampled memory peaked at
8,548 MiB versus 8,469 MiB previously. The new build's peak changed by only
4 MiB from the second to the ninth cycle. The cause of the extra memory is open.

All 384 measured states matched the previous build at preview and full detail.
A 12-frame 4K animation with range and visibility keys reduced uploads from
83,366 to 30,602 bricks per backend with identical frames. The standard 50-frame
export also matched on both backends. Under a 1,680 MiB Vulkan residency limit,
one unchanged channel lost its backing. Atlas restored its 357 bricks and kept
the other unchanged channel mapped. All ten states matched.

### Transfer function editor during range changes

On the M5 Pro, an offscreen Qt editor alternated between two prebuilt 8-bit
images 20 times before processing queued events. Medians below cover four
runs per build in both execution orders against `80357fda`. UI time sums the
image replacement calls. Elapsed time includes delivery of the final histogram.
These measurements exclude volume conversion and GPU rendering.

| Image dimensions | UI time, before → after (ms) | Elapsed time, before → after (ms) |
| --- | ---: | ---: |
| 512 × 512 × 99 | 239.9 → 0.027 | 258.6 → 28.2 |
| 512 × 512 × 512 | 1,173.8 → 0.035 | 1,239.6 → 116.4 |

When the first worker finished just before replacement and its notification
was still queued, the old editor lost the plot in all 40 trials. The revised
editor displayed the final histogram in all 40. With replacements spaced
16 ms apart on the larger fixture, all six final plots matched independent
renders. The last edit took 33–90 ms to reach the final plot because an
active scan can finish before the latest one starts.

### Interactive display range edits at 4K

On the M5 Pro, an offscreen 3840 × 2160 Qt canvas rendered opaque MIP while
the lower bound advanced from 0 to 20 at 16 ms intervals. Each row covers
eight sequences, split between spin box steps and absolute edits, with run
order reversed across processes. The histogram editor was closed. All 64
final images matched a single edit to the same range on the same backend.

Times are medians in milliseconds. The response column measures the longest
wait in each sequence from an edit to the UI receiving its parameter change.
The final paint column measures time from the last edit until Qt painted the
last distinct image. Neither measures GPU time or display scanout.

| Volume | Backend | Refinement | Longest response | Final paint |
| --- | --- | --- | ---: | ---: |
| Paged | Vulkan | Current | 41.4 | 70.4 |
| Paged | Vulkan | Wait for idle | 9.4 | 70.0 |
| Paged | Vulkan | Yield between passes | 9.2 | 80.7 |
| Paged | OpenGL | Current | 180.6 | 342.4 |
| Paged | OpenGL | Wait for idle | 37.9 | 203.9 |
| Paged | OpenGL | Yield between passes | 38.6 | 207.4 |
| Resident | Vulkan | Current | 67.1 | 115.3 |
| Resident | OpenGL | Current | 139.3 | 255.5 |

Both alternatives were experiments. Reusing the 32 ms navigation idle timer
increased median channel preview replacements from 9.5 to 13 on Vulkan and
from 5 to 9 on OpenGL. Keep the current schedule. See the
[resident range measurements](#native-size-resident-display-range-edits).

### Background depth when blending volumes

The December 28 Intel Mac handoff traced a missing checkerboard on the UHD
630 to a near-zero background depth sampled by Blend Delayed. Only enabling
depth writes and explicitly exporting the far plane together restored the
volume. The driver mechanism remains unknown. Preserve loaded depth and the
foreground occlusion comparison.

On the M5 Pro, all 16 checkerboard captures after `2003ecf9` matched the
previous build. PPLL and Blend Delayed agreed for direct and tiled output
with a gradient, hidden or uniform background and with native sampling.
Two launches per build in opposite orders produced identical RGBA frames
at 4K (96 captures across both raster merging settings) and on the dense
PPLL scene (28 captures). Excluding each launch's first frame, median GPU
time at 4K with normal merging went from 4.659 to 4.666 ms. With merging
disabled the isolated background pass went from 0.423 to 0.436 ms.
Keep the explicit write for cleared depth attachments.

### Native-size resident display range edits

On the M5 Pro, a same-size preview of the three-channel LSM from
`testscene4.scene` copied 294 MiB per edit. Reading the loaded snapshot
directly and retaining independent outputs reduced median CPU time to
narrow one channel from 77.1 to 39.6 ms, adjust it again from 57.7 to
39.7 ms and restore it from 19.8 to 7.1 ms. Two launches per build in
opposite orders used four five-edit cycles each, excluding the first
cycle. On three synthetic 512 × 512 × 99 channels with 12-bit values in
16-bit storage, repeated edits went from 19.0 to 9.8 ms. Cached and paged
controls showed little change.

The 4K offscreen Qt runs used the LSM, opaque MIP and four launches per
build and backend against `e7451547`. Each launch included a single edit
and two sequences of 20 edits at 16 ms intervals. Times are medians from
the last edit to the last distinct paint. The export column measures the
rendering pipeline interval for 22 warm frames per build and backend from
two direct 12-frame 4K exports with range keys. All 96 export captures
matched their corresponding frames on the same backend.

| Backend | Single edit (ms) | Rapid edits (ms) | Export (ms/frame) |
| --- | ---: | ---: | ---: |
| Vulkan | 115.1 → 73.7 | 113.0 → 118.7 | 91.2 → 69.0 |
| OpenGL | 155.7 → 119.0 | 245.5 → 152.9 | 142.4 → 120.4 |

Vulkan painted six or seven images during rapid edits, up from five.
Six paints finished in 66–68 ms after the last edit, seven in 118–123 ms.
Two further runs per build at each of seven intervals from 8 to 50 ms
reduced the longest parameter response and increased paint counts at
every interval. Only the 16 ms case failed to improve median final paint
time. Keep the scheduler unchanged. Profile the remaining intensity
conversion before deciding whether to coalesce more edits.

### Integer display conversion

Against `7d8158c6` on the M5 Pro, splitting a large channel across
workers reduced median CPU time for a repeated LSM range adjustment from
38.4 to 7.1 ms. Restoring the full range still took about 6.3 ms. The
12-bit fixture went from 9.8 to 1.9 ms per adjustment. The same alternating
launch protocol as above checked 640 edit states across eight fixtures.

Keep individual brick lookups serial and capture the input, table and
output pointers by value. Capturing by reference caused repeated pointer
loads in the inner loop. With the final loop, warm 64³ and 128³ batches
from 8-bit and 16-bit sources took 21–31% less time with one reader and
14–23% less with 15 concurrent reads. All 5,120 padded bricks matched a
scalar reference. These reads bypassed the converted cache and required
no fresh tile decodes.

Repeating the 4K LSM protocol above gave these medians. During bursts of
20 edits at 16 ms intervals, distinct Qt paints rose from 7 to 12.5 on
Vulkan and from 4 to 5 on OpenGL. Across the additional 8, 25, 33 and
50 ms intervals, both backends also finished painting sooner. All 160
settled images and 96 export captures matched within each backend. The
export measures the rendering pipeline with animated range changes and
excludes video encoding.

| Backend | Single edit (ms) | Rapid edits (ms) | Export (ms/frame) |
| --- | ---: | ---: | ---: |
| Vulkan | 70.7 → 42.9 | 110.2 → 43.8 | 62.0 → 30.8 |
| OpenGL | 118.9 → 90.7 | 162.1 → 115.5 | 122.4 → 86.0 |

The paged NIM from `testscene1.scene` needed multiple refinement passes.
The single-edit and 16 ms burst medians fell from 64.1 to 56.4 ms and
79.4 to 53.7 ms on Vulkan, and from 189.1 to 184.5 ms and 318.5 to
277.8 ms on OpenGL. All 96 settled states matched. Full-range resets
changed little on either workload. Keep the scheduler unchanged.

In a separate OpenGL experiment, replacing the contents of a matching
98 MiB texture reduced the median upload call from 47.9 to 42.5 ms and
single-edit latency from 92.2 to 86.4 ms. Seven of eight bursts painted
six images instead of five, but median time to the final paint rose from
103.5 to 144.6 ms. All 48 settled states matched. Keep the existing upload path for burst edits.

### Fractional display ranges

On `74d6eee9`, a range of [12.2, 12.9] produced the same 4K image as
[0, 255] on the resident LSM and paged NIM with both backends. In a
two-brick fixture a voxel of intensity 12 was black in a skipped brick
but displayed as 12 in a brick containing a single 13. Narrowing the
endpoints to integers had triggered full-range conversion. The initial
contrast adjustment on higher bit depths can also give fractional limits.

Clip and scale using the actual limits. For [12.2, 12.9], 12 maps to 0
and 13 to 255, exactly like [12, 13]. Preserve the full-range request
when the supplied bounds are equal. Keep whole 64-bit offsets exact
before scaling and round the cached maximum upward when necessary so
the empty-block check cannot discard a visible code. The converted-region
disk key changed. Raw previews and source tiles remain reusable.

On the M5 Pro, two 15-frame sequences at 4K on each backend covered
the LSM and NIM. All 60 frames matched a repeat after restarting, all
28 integer-window controls matched the old application, and all narrow
windows matched the corresponding integer thresholds. Separate 8-, 12-
and 16-bit fixtures matched independently mapped R8 images on both
backends. For a lower bound at 2% of a full unsigned span, the corrected
mapping moved 116 of 4,096 codes and 90 of 65,536 codes down one R8
level. The impact on rendered pixels depends on the intensity distribution.

Median whole-channel conversion for 512 × 512 × 128 voxels stayed within
1.6% of the previous build. With warm source tiles and the converted cache
bypassed, median batch times across 64³ and 128³ bricks varied from 3.4%
faster to 2.0% slower. The 16-bit batches tended to be slightly slower.
Each build ran six times in alternating orders. All 46,080 padded bricks
matched their respective scalar references.

### Display conversion for wider source types

On the M5 Pro the same worker split now covers arithmetic scaling. For
1024 × 1024 × 32 voxels and a fresh R8 output, median conversion fell
from 15.53 to 2.54 ms for unsigned 32-bit integers and 15.54 to 2.38 ms
for floats. Each mode had 24 retained samples across three launches.
All outputs matched serial conversion byte for byte. Splitting a full-range
8-bit copy did not help with a fresh destination. Keep the ordinary copy.

The native canvas used the three-channel LSM values stored as unsigned
32-bit integers. Each row covers four launches per mode in both orders at
2560 × 1440. All 240 settled images matched their per-backend references.

| Source | Single edit to paint, serial → parallel | Paints for 20 steps at 16 ms |
| --- | ---: | ---: |
| Vulkan, 80 planes loaded in memory | 72.47 → 52.04 ms | 8 → 16 |
| Vulkan, all 98 planes from a file-backed image | 162.03 → 143.43 ms | 4 → 4.5 |
| OpenGL, all 98 planes from a file-backed image | 142.58 → 124.05 ms | 4 → 5 |

#### Region cache contention and preview reuse

The 98-plane raw preview occupied 1,176 MiB. On this machine the region
cache had 30 segments of about 492 MiB, so no segment could hold it. An
isolated Vulkan test used ten segments at the same total budget. Median
source retrieval per edit fell from 64.19 to 0.02 ms, single edit to
paint from 131.88 to 57.25 ms, and paints for 20 steps at 16 ms rose
from 5 to 13.5. All 80 settled images matched. This was a separate
instrumented comparison.

Eight segments left more space for bricks alongside the preview. With
15 workers on the 30 GiB volume, 32,768 warm 64³ lookups went from 3.86
to 6.83 ms against 30 segments. Including the brick copy, 1,024 reads
went from 1.37 to 1.39 ms. For 192 reads of 128³ bricks with copies the
times were 2.62 and 2.63 ms. Both sizes used four launches per layout.

Skipping LRU updates when a lock was busy sped up lookups in isolation.
In a separate stress test we filled 80% of the cache with weighted keys,
reread the older half concurrently, then inserted another 40%. Skipping
updates lost 39% of those recently read 64³ entries across eight key sets.
The normal locking policy retained all of them. Keep that policy for
bricks and previews. A preview can still be displaced by later reads.

The budget-based policy selected eight segments on the same machine.
Four launches per build and API in both orders used the full 98-plane
input with parallel scaling enabled. All 160 settled images matched
their per-API references.

| Native canvas | Single edit to paint, old → new | Paints for 20 steps at 16 ms | At 8 ms |
| --- | ---: | ---: | ---: |
| Vulkan | 127.11 → 56.14 ms | 5 → 14.5 | 3 → 7 |
| OpenGL | 119.10 → 40.29 ms | 5 → 14 | 3 → 8 |

Across 56 Vulkan 4K runs the 400 frame hashes and 1,032 paging records
agreed by workload and frame, including runs with a 128 MiB region budget
and thousands of evictions. In the final paired runs, median refinement
after two warm-up frames varied from 1.7% faster to 1.0% slower across
stationary MIP, MIP and DVR under pressure, and three-channel MIP.

### Resident volume uploads during display range edits

On the M5 Pro, the 4K LSM workload above updated 98 MiB per changed
channel. An OpenGL pixel unpack buffer reused across groups of planes
outperformed both direct client uploads and a full-channel buffer.
Staging 4–32 MiB at a time gave similar results. Keep staging bounded
and leave small textures on the direct path.

With four launches per build in alternating order against `5d45bfa2`,
median time to the last distinct Qt paint fell from 91.7 to 45.7 ms
for one edit and from 129.3 to 41.1 ms after 20 edits at 16 ms intervals.
The burst produced ten distinct paints, up from five. The last paint
also arrived sooner at 8, 25, 33 and 50 ms intervals. All 112 settled
canvas images matched the two reference states for the original and
adjusted ranges.

Four direct 4K exports per build and workload gave these median
rendering times after frame zero, excluding file encoding. All 104
OpenGL frame pairs and 60 paging records matched.

| Range edits | Before (ms) | After (ms) |
| --- | ---: | ---: |
| Resident LSM, one channel | 91.6 | 38.5 |
| Resident LSM, three channels | 204.3 | 60.6 |
| Full-resolution paged NIM, one channel | 386.6 | 377.0 |

On the paged NIM, median time to the final paint after rapid edits fell
from 301.7 to 249.6 ms across three launches per build. Releasing the
408 MiB brick buffer took a median 69.9 ms over seven transfers in one
instrumented export. The directory and table updates took 0.23 ms.
Include buffer release in the brick upload interval. The wait can move
between rendering stages, so use end-to-end times for comparisons.
After correcting the timer boundary, two more paired runs measured
391.1 versus 380.3 ms per warm frame. The paged export benefit is small.

With staging deliberately unavailable, all 21 OpenGL frames matched
the normal path across the LSM, paged NIM and 30 GiB close-up. Recheck
buffer reuse stalls on discrete GPUs.

In separate Vulkan trials, parallelizing the host copy reduced median
upload time from 3.93 to 3.07 ms. Splitting the upload across submissions
saved less. The parallel copy reduced warm rendering time by about 4%
for one and three edited channels, but could add a paint and delay the
final image during rapid edits. Keep the existing Vulkan upload path.

### One composited volume at 4K

On the M5 Pro, instrumenting the OpenGL LSM workload with completion
waits moved 16.9 ms of earlier drawing out of the readback interval.
Readback itself took 4.2 ms. Resolving one merged image directly reduced
the transparency stage from 6.9 to 0.8 ms. With Vulkan PPLL the same
shortcut removed the fragment-count readback and one submission.
At native 3840 × 2160 it avoided 128 MiB of PPLL buffers in this scene
or 411 MiB of OpenGL peeling attachments. With 2×2 supersampling the
figures rose to 511 and 1,645 MiB respectively. These are logical
resource sizes. A pool can retain memory allocated for earlier scenes.

Compared with `4f068bb3`, single-tile 4K exports gave the following
median warm render times in ms, including readback and excluding PNG
encoding. Each process rendered 12 frames with three visible channels.
Timing excluded the first frame. Execution order alternated across
four launches per build at native resolution and two with 2×2 geometry
supersampling. All 240 decoded frames matched within each backend.

| Display range | OpenGL DDP | OpenGL direct | Vulkan PPLL | Vulkan direct |
|---|---:|---:|---:|---:|
| One edited channel | 40.0 | 34.0 | 32.0 | 29.6 |
| Unchanged | 26.6 | 20.9 | 20.7 | 18.0 |
| One edited channel, 2×2 | 60.5 | 37.0 | 38.9 | 30.2 |

For 20 range edits sent 16 ms apart to a 4K Qt canvas, median time
from the last edit to the final distinct paint fell from 53 to 43 ms
on OpenGL and from 48 to 44 ms on Vulkan over eight bursts per build.
With 2×2 supersampling and the axis visible, four bursts per build gave
116 to 70 ms and 55 to 37 ms respectively. Median paint counts rose
from 7 to 10 and 11 to 12 in the latter runs. Final images matched.
The sample is small and ends at Qt painting, before monitor presentation.

Another 136 frames matched across the paged NIM, 30 GiB close-up,
translucent volumes, overlays, mixed layers and tiled exports. The
default tiled Vulkan export also matched under a 1,680 MiB budget.

Vulkan GPU time at native resolution fell from 19.0 to 17.0 ms.
Raycasting and merging still took about 16.4 ms.

### One volume with opaque geometry

On the M5 Pro, a 4K Vulkan PPLL scene combined the 30 GiB volume with
201 SWCs. Compared with `b2756cb2`, resolving the image against opaque
depth directly reduced median preview plus refinement time from 77.9
to 69.8 ms, or from 104.6 to 80.7 ms with 2×2 supersampling. Each
comparison used 32 warm camera updates across both execution orders.
The passes avoided 232 and 928 MiB of list storage respectively. Pure
volume and mixed translucent geometry controls changed by less than 1%.
Tiled 4K PNG export also changed by less than 1%.

All 198 preview and refinement comparisons matched in displayed color,
raw color and depth. Eight tiled exports matched, including 8K and
constrained 4K. Check camera release latency separately from throughput.
Across 12 drags of 26–37 moves at 8 ms intervals without supersampling,
the median number of distinct paints during motion increased from five
to six, but median release to final Qt paint increased from 79 to 90 ms.

On the UHD 630 under macOS, the direct resolve sampled zero instead of
the clear depth of one at 3,520 pixels in the 64 × 64 test. All were
outside the foreground node. Changing samplers or splitting submissions
did not restore the volume. Intel GPUs on macOS
use the list path when opaque depth is present. It matched the previous
preview and final images exactly. Volume-only draws and the Radeon keep
the direct resolve. Retest cleared depth before lifting this restriction.

### Camera response during mixed-scene previews

On the M5 Pro, compare with `a02b0015` at 3840 × 2160. Match each
camera input to its render token and the first Qt paint of that pixmap.
The table gives medians across eight paired drags per scene in both
execution orders, with moves at 8 and 16 ms intervals. Display age
includes the time a view remains on screen between paints. Timing ends
at Qt paint and excludes monitor presentation.

| 30 GiB volume with geometry | Input to paint (ms) | Mean display age per drag (ms) | Distinct updates/s | Release to final paint (ms) |
|---|---:|---:|---:|---:|
| 201 SWCs | 65.0 → 53.1 | 76.9 → 69.1 | 24.0 → 22.1 | 89.1 → 73.0 |
| Same with 2×2 supersampling | 77.3 → 59.8 | 92.6 → 78.5 | 19.4 → 18.4 | 99.6 → 90.0 |
| SWCs and translucent meshes | 82.6 → 64.0 | 104.7 → 89.9 | 15.7 → 15.8 | 97.1 → 80.2 |

Coalescing all moving frames reduced opaque geometry throughput from
59 to 46 updates/s in a separate trial. With the volume alone, waiting
for the previous preview did little for display age. Restrict the
policy to progressive views with both volume and geometry filters.

### Overlap resident DVR texture lookups

On the M5 Pro, nested timestamps inside one Vulkan recording gave
implausible 0.002 ms draw intervals. With raster grouping disabled for
profiling, the three channel draws and the merge took 14.91 and 0.49 ms
for MIP, or 24.41 and 0.56 ms for DVR. The split and grouped MIP images
matched. Keep the existing channel merge.

The resident DVR shaders now fetch one voxel ahead to overlap independent
volume and transfer-function reads. Each ray can leave one unused fetch at
early saturation or the iteration limit. Private builds fetching three or
five samples together saved a little more on long DVR rays, at the cost
of additional unused reads and extra control flow at the end of the ray.
Grouping global MIP reads saved at most about 2% in these views.

With the linear opacity cap, lookahead matched all 80 default-rate
frames against the shaders from `6f6812c2`. The
three-channel LSM ran at 3840 × 2160 with normal raster grouping. Each
version ran twice in opposite orders. Times are medians in ms over
18 warm frames, including readback and excluding encoding.

| View | OpenGL before / after | Vulkan before / after |
| --- | ---: | ---: |
| DVR, front | 30.37 / 28.48 | 26.55 / 24.33 |
| DVR, oblique | 93.58 / 88.95 | 90.52 / 84.86 |

Before the opacity correction, lookahead alone matched the baseline
in 304 comparisons including lower rates, opaque and translucent
transfer functions, slices, tiled exports and paged volumes. A
257-sample regression checks the inner-loop boundary, the exit face,
first-hit depth against a slice and early saturation in the reverse view.

With lookahead alone at 4K, a fixed burst of 20 display-range edits could add a paint and
delay the final image. Varying the burst length from 12 to 27 edits
at 16 ms intervals gave 32 bursts per build and backend. Median time
from the last edit to the final distinct Qt paint went from 69.6 to
58.5 ms on Vulkan and 73.7 to 72.2 ms on OpenGL. Total distinct paints
went from 284 to 302 and 262 to 263 respectively. Final images matched.
These timings end at the canvas paint event. Treat the OpenGL
interaction difference as inconclusive.

### Reusing the transfer color at zero intensity

On the M5 Pro at 3840 × 2160, the wide 30 GiB view used a 512 × 512 × 169
preview. The final adaptive draw selected level 2 with 6,349 × 4,865 × 43
voxels. The preview retains all Z slices even though it reduces X and Y.
At rate two, shader counters recorded 2.46 billion DVR samples in the
preview and 503 million in refinement at the first pose. About 46% of
the preview samples were exactly zero. MIP sampled 2.48 billion and
506 million respectively, but already transfers only the winning peak.

Single-channel DVR draws now look up the actual transfer color at zero
once per ray. Keep ordinary reads for packed Vulkan channels and mapped
bricks. Reusing zero there raised the three-channel front-view draw from
19.2 to 21.8 ms and the wide-view refinement draw from 21.6 to 23.2 ms.
Both regressions repeated in reverse order.

Median 4K render time in ms with synchronous readback, before and after
reuse, across both orders. The resident comparisons used 16 warm returns to
the same pose. The preview used 24 warm frames alternating between two poses.

| DVR view | Vulkan | OpenGL |
| --- | ---: | ---: |
| 30 GiB preview | 40.03 → 34.96 | 45.19 → 40.06 |
| LSM, first channel | 11.58 → 9.66 | 14.91 → 12.58 |
| LSM, first channel oblique | 13.76 → 13.18 | 14.85 → 13.06 |
| LSM, three channels | 20.93 → 21.06 | 36.28 → 32.25 |
| Dense synthetic control | 9.91 → 9.95 | 13.39 → 13.52 |

With almost no zeros to reuse, four more dense runs per build gave
9.96 → 9.99 ms on Vulkan and 13.37 → 13.76 ms on OpenGL.
All 520 initial timed buffer pairs matched. Separate checks included changing
the transfer function to make zero visible, both opacity corrections,
raw Vulkan scene color and depth, and tiled 4K captures.

On the same 4K volume, 40 paired Vulkan camera drags at 8 and 16 ms
input intervals increased median distinct updates/s from 21.4 to 24.7.
Mean display age per drag fell in 39 pairs, with medians of 65.7 and
59.4 ms. Release to final Qt paint varied with drag length. At 32 moves
it rose from 59.3 to 64.2 ms. Across all lengths it fell from 68.0 to
66.2 ms, improving in 23 pairs. Eight paired OpenGL drags at 32 moves
increased median changed pixmap paints/s from 18.7 to 22.5.

### DVR opacity across sampling rates

At rate 0.5, dividing an opaque blue sample's alpha by the rate gave
it twice the remaining weight. With translucent red in front, both APIs
returned (85, 0, 170) instead of (128, 0, 127) under linear scaling.
The shared DVR compositor caps each sample before weighting color and
alpha. Both the resident test and a paged ray crossing into its 33rd
brick reproduced the error on both APIs.

Exponential correction, `1 - (1 - alpha)^(1 / rate)`, is now the default.
On the M5 Pro, a 16-voxel slab at opacity 32/255 gave center alpha 226
on OpenGL and 225 on Vulkan at all six rates from 0.25 to 8. With linear
scaling the same pixel ranged from 222 to 240 and 221 to 239 respectively.
The reference interval follows the selected level's voxel step. Physical
spacing and viewing direction can still affect the result.

At the default rate the front 4K LSM changed at about 1.6 million pixels
per API. The linear compatibility setting reproduced all 152 frames from
the capped linear build. At rate one, and in MIP, Local MIP, ISO and X-ray,
both settings matched.

Median 4K render times in ms on the same machine, with both execution
orders and the initial frame excluded. Earlier opacity saturation can
change the number of samples. The faint LSM control used constant
opacity 1/255 to keep rays traversing the volume.

| View | OpenGL linear / exponential | Vulkan linear / exponential |
| --- | ---: | ---: |
| LSM, front | 28.68 / 28.77 | 24.61 / 25.04 |
| LSM, oblique | 90.17 / 93.07 | 87.18 / 88.80 |
| LSM, faint | 28.69 / 29.02 | 24.19 / 25.07 |
| Paged NIM, 0515_3to33 | 213.09 / 220.24 | 198.18 / 198.65 |
| 30 GiB paged view | 136.71 / 138.82 | 130.67 / 126.91 |

In the 30 GiB view with exponential correction the Vulkan raycast, layer
copy and merge batch took 97.35 ms, block discovery 26.75 ms and preview
0.13 ms. A private Vulkan build kept RGB premultiplied within each ray
and preserved the paused-ray format. It saved 1–2% on the resident
views but took 3.7% longer on the 30 GiB view and changed some pixels
by one level. Keep the existing accumulator.

At rate two, isolated Vulkan trials of `1 - sqrt(1 - alpha)` and
`alpha / (1 + sqrt(1 - alpha))` showed no consistent speedup over
the power function. Both changed all 32 final frames per variant.
In two tiled 4K captures, 254–431 pixels changed by one level per
comparison. Keep the general exponential calculation.

### Paged transfer lookups and empty bricks

On the M5 Pro, starting the transfer lookup one sample earlier preserved
the 4K images but increased Vulkan raycasting batch time from 97.23 to
108.25 ms on the 30 GiB close-up and from 152.17 to 171.33 ms on
`0515_3to33`. Replacing the lookup with arithmetic for a linear ramp
saved 2.29 ms on the close-up but changed 105,534 pixels by one level.
Keep the current one-voxel lookahead and texture lookup.

Both APIs skipped zeros in known-empty bricks even when they were visible.
The regression measured alpha 166 in a mapped brick and 0 in an adjacent
empty brick for equal rays. Local MIP also crossed an empty gap and chose
255 over a qualifying peak of 160. Adding a bright voxel outside the
view forced the empty brick into the cache. That changed seven of eight
frames per API before the fix. Afterward all eight matched on each API,
including a 513-sample ray. Repeating with linear opacity and sample-level
LOD transitions also gave identical frames within each configuration.

Testing for empty pages inside the mapped sampling loop increased the
Vulkan close-up batch from 96.72 to 108.66 ms. Handling zeros on the
empty path keeps the production loop unchanged.

Median 4K frame render times in ms before and after the correction.
Each case ran in both orders, with five frames after warm-up per run.
All 72 paired frames matched at the original settings.

| View | OpenGL before / after | Vulkan before / after |
| --- | ---: | ---: |
| 30 GiB close-up, DVR | 141.77 / 141.60 | 130.36 / 128.74 |
| `0515_3to33`, DVR | 222.57 / 224.46 | 203.25 / 202.57 |
| 30 GiB close-up, MIP | 116.04 / 115.28 | 110.65 / 111.47 |

### Transparent regions in mapped bricks

Keep ordinary DVR on the existing path. On the M5 Pro at 3840 × 2160 with a linear opacity
ramp, 35.23% of the 30 GiB close-up's mapped samples had zero opacity. None of its 17,764
uploaded bricks were entirely zero. In the overview only 0.16% of mapped samples belonged to
such bricks. In the first channel of `0515_3to33`, 95.56% of samples were transparent and no
whole brick qualified. The counters excluded preview data, known-empty pages and unused lookahead.

Private builds measured each padded R8 maximum after conversion. For each channel they searched
the actual RGBA8 transfer table from zero for the first possible contributor. For DVR any
positive alpha counts. For ISO the search stopped at the lower edge of the hit band after
accounting for sampling rate. [Linear filtering](https://docs.vulkan.org/spec/latest/chapters/textures.html)
can cross the band between two entries. Both modes included the neighboring entry and an
experimental margin of two intensity levels. Only ISO used an additional two-level opacity
margin. The table-driven prototype retained the mapped page, sample positions and 255-step cadence.

Median warm refinement in ms across both execution orders, eight alternating camera views
per configuration after warm-up. This measures completed refinement passes, excluding preview
and Qt presentation. The DVR cutoff is a diagnostic curve with zero alpha through half scale.
ISO used the linear ramp at rate two and ISO value 0.5.

| 4K view | Vulkan baseline → prototype | OpenGL baseline → prototype |
| --- | ---: | ---: |
| 30 GiB close-up, ordinary DVR | 127.73 → 127.60 | — |
| 30 GiB close-up, DVR cutoff | 119.29 → 105.83 | — |
| 30 GiB close-up, ISO | 155.76 → 112.51 | — |
| Three channels, DVR cutoff | 123.18 → 98.49 | 154.63 → 123.79 |
| Three channels, ISO | 147.70 → 97.28 | 164.84 → 116.60 |

Computing the maximum on the Vulkan upload thread cost about 140 ms for the initial close-up.
The timings above use the read workers for new Vulkan bricks. Cold times varied across launches.
At 1,680 MiB, rescanning restored bricks raised warm overview refinement from 146 to 163 ms for
ordinary DVR and 148 to 157 ms for ISO. Reusing the maximum for the same host pixels in a
separate paired run gave 146 → 147 ms for DVR and 148 → 137 ms for ISO. Both runs used
ten return views per configuration. Strict residency disables GPU timestamps.

Across the fixed-cutoff, table-driven and host-reuse experiments, all 1,795 paired buffers
matched the baseline, including 16 tiled 4K stills. All 187 paired Vulkan raw color and depth
checks and 952 non-timing paging records matched. Controls included a visible zero, a narrow
interior peak, a faint positive alpha and explicit interpolation. These are repeated renders
and progressive passes on two datasets.

These results rule out rescanning restored bricks. The biggest benefit is for ISO. The
experimental margins lack a portable error bound for the two filtered lookups. A false skip
can remove the first visible surface. Keep the measurements as evidence and leave the
runtime sampler, page entries and host copies unchanged.

### Brick-level selection and repeated discovery

The default draw used to reconsider resolution after 255 samples even
inside one brick. Discovery skipped to the boundary. In the 97 × 97
perspective regression, one pixel spans 1.61 voxels at entry, 3.12 at
sample 255 and 4.61 at the next brick. Discovery requested levels 0 and
2. The draw paused for level 1 and lost the peak at x = 162 until another
camera loaded that page. Continuing at level 0 keeps the peak and leaves
the per-sample transition experiment independent. In a 98 × 98 export on
the M5 Pro, returning to the same view changed 100 pixels per backend
before the fix and zero afterward.

Paired 4K tests used two execution orders and the sequence A A B A A C A A.
All 96 paired images matched. The table shows median render time in ms
for the five warm A frames per run. Vulkan discovery is the nested compute
scope with full profiling, already included in render time.

| View | OpenGL before / after | Vulkan before / after | Vulkan discovery after |
| --- | ---: | ---: | ---: |
| 30 GiB close-up, DVR | 141.41 / 143.12 | 132.53 / 131.22 | 27.46 |
| Three-channel NIM, DVR | 254.12 / 255.26 | 231.39 / 232.37 | 47.50 |
| 30 GiB close-up, MIP | 118.97 / 118.83 | 113.75 / 112.48 | 27.39 |

Separate traces recorded ordered request lists on both APIs. The 30 GiB
view repeated all 2,195 IDs on camera return. With 1,024 slots at 1,680 MiB,
the first view needed three rounds with 2,195, 1,171 and 373 requests.
On `0515_3to33` all three channels requested identical lists of 1,360 IDs
at each of seven frames. A small camera shift replaced 136 of those IDs
without changing the count. Raising only the first channel's minimum
to 120 reduced its repeat demand to 359. The other two still needed 1,360.

### Sharing first-round volume requests

On the M5 Pro the three-channel view above needed one discovery instead
of three. It retained three independent page fills and draws. These are
median 4K render times in ms against `f1584996` using both run orders
and the same five warm A frames per run. The Vulkan nested compute
scope fell from 47.53 to 16.24 ms for DVR and 47.62 to 15.42 ms for MIP.

| View | OpenGL before / after | Vulkan before / after |
| --- | ---: | ---: |
| Three-channel DVR | 257.48 / 192.35 | 232.65 / 200.91 |
| Three-channel MIP | 209.76 / 145.19 | 199.19 / 167.05 |
| Single-channel 30 GiB DVR | 142.68 / 144.80 | 130.96 / 131.94 |

The single-channel control ran no shared passes. A stationary repeat
with 26 warm frames per build measured 142.03 / 141.99 ms on OpenGL and
130.06 / 129.27 ms on Vulkan. Across the timing runs and additional tests
of range and transfer edits, sparse channels, proxy rays, raster discovery
and memory pressure, all 313 paired exports and 780 paging records matched.

An isolated 4K rendering-engine test alternated two views 150 units
apart. It switched sharing off and on in both orders and traced the IDs
passed to each fill. All 48 paired final buffers and all 144 ordered
request lists matched. After the first two views, 20 measurements per
configuration had no transfers. Time from preview to finished buffer
fell from 275.06 to 212.85 ms on OpenGL and from 239.17 to 208.92 ms
on Vulkan. The preview itself precedes discovery. The test used synchronous
readback and excluded desktop presentation.

With the first channel's minimum at 120, the initial discovery still
served all channels. On subsequent views the first channel skipped
known-empty bricks, and the other two shared a separate list. With a
four-ID budget or 1,024 slots for the 1,360 requests, both tests kept
independent discovery. Keep reuse within a single refinement cycle.

### Completing a partial group of volume requests

On the M5 Pro, moving the eye 1,200 units along X in the interactive
test above raised the longest request list from four to five bricks.
At the default limit of eight IDs per ray, the previous build ran two
discovery passes per channel. Recognizing the partial second group let
all three channels share one discovery. Each still checked 1,577 brick
requests against its own cache and performed its own draw.

Median time in ms from preview to finished 4K buffer against `f512a453`.
Each comparison used both execution orders and 20 warm views per build
with no transfers. The test excluded desktop presentation.

| Three-channel DVR | OpenGL before / after | Vulkan before / after |
| --- | ---: | ---: |
| Oblique, five IDs | 301.74 / 184.05 | 223.21 / 179.04 |
| Front, four IDs | 210.22 / 211.50 | 207.43 / 207.00 |

With the limit reduced to four IDs, the front view still required a
follow-up check. Across these three interactive comparisons, all 144
paired buffers and 432 ordered request lists matched. At 4K, a partial
group also saves OpenGL a 126.56 MiB readback when another attachment
would otherwise be checked.

The 30 GiB close-up used exactly eight IDs. Default 4K export render
times were 142.84 / 142.03 ms on OpenGL and 129.64 / 130.59 ms on Vulkan.
With 128-voxel bricks and a four-ID limit, the three-channel front view
needed only three IDs. Render times fell from 233.94 to 168.44 ms on
OpenGL and from 221.28 to 185.32 ms on Vulkan. All 270 paired exports
and 706 paging records matched across the timing and regression runs.

The Vulkan discovery time on the 30 GiB view rose from 26.35 to
27.16 ms in the first comparison. A stationary repeat with 26 warm
frames per build gave 27.29 / 27.00 ms. A private shader combining
slot masks instead of taking the maximum measured 27.37 ms.

OpenGL interactive volume discovery now matches the ray buffer extent.
Previously, a half-size target changed the camera-return image and a
1.5× target took two views to the 100-round limit. Both scales now
match the full-size reference in one volume round per view.

### DVR precision across a pause

With four IDs per ray the cold 30 GiB close-up needed another fill.
The warm view already had those pages. Their 4K images differed by one
RGB level at 31 pixels on Vulkan and 34 on OpenGL, with identical alpha.
The usual request limit gave identical cold and warm images. Neither
case used cross-channel sharing.

In private builds, changing just the ray color accumulator from RGBA16
UNORM to RGBA32F eliminated the cold/warm differences on both APIs. The
same change eliminated 390 Vulkan and 379 OpenGL differences in a 1080p
oblique three-channel view. In that view one brick was loaded a frame
earlier with the wider accumulator. Requests can change if a resumed
ray reaches full opacity at a different sample.

In a steeper three-channel view, a 4K capture needed up to 22 IDs per
ray. With the interactive limit of eight IDs, the cold frame paused
to load more bricks. Compared with the warm frame, 206 Vulkan and 230
OpenGL pixels changed by one RGB level. Alpha matched. At 1080p, 45
and 55 pixels changed respectively. Both builds reproduced these
differences. With 32 IDs, both cold and warm captures matched the warm
eight-ID capture. Returning to the same view after moving the camera
also reproduced the warm image at each limit.

### Selective DVR accumulation

An M5 Pro experiment at `64fd967b` kept RGBA16 for draws known to finish
and wrote RGBA32F when a ray might resume. The decision comes after
page filling. Vulkan had to defer target selection and check the page
cache generation. The final channel layers stayed RGBA16.

Selective and always-wide accumulation matched in all 156 paired exports.
Against the current build, 50 of 172 selective frames differed. Every
change was one RGB level with identical output alpha. The largest count
was 7,419 pixels in a 4K frame.

At 1,680 MiB the 30 GiB Vulkan close-up needed three fills even with 32
IDs per ray. Its first 4K frame differed from the uninterrupted reference
by one RGB level at 6,456 pixels with the current accumulator. Both wider
variants matched the reference across all four frames.

Changing the memory budget can also change the hardware interpolation
grid. With explicit interpolation on both layouts, the steep three-channel
view differed at 3,351 pixels in the first constrained frame and 3,387
in the repeat. All four selective frames matched the uninterrupted
reference. Interpolation precision alone cannot preserve a paused sum.

Each wider color target adds 63.28 MiB at 4K. In the steep view with
eight IDs the two wide targets needed 379.69 MiB including ray position
and depth. Selective allocation retained another narrow target, bringing
the pool to 506.25 MiB versus 253.13 MiB today. With 32 IDs and no pause,
the selective path needed only the narrow format. The Vulkan pool could
also reclaim free targets under pressure. Four of the 27 paired export
runs differed in paging records despite identical output.

Keep the current formats. Reserving both widths increases retained memory
in the very case where precision matters. Single-pass views now avoid the extra target
where possible. See [first-round outputs](#first-round-outputs-and-exact-request-limits).

### Interactive request limit and DVR pauses

In the steep view, increasing the interactive limit from eight IDs per
ray to 32 let the three channels share a complete discovery. At 4K the
warm view took three refinement updates instead of six. The current
format with 32 IDs matched the selective result with eight IDs in all
32 paired interactive buffers across OpenGL and Vulkan. A larger limit
cannot prevent a pause when the requested data exceeds cache capacity.

M5 Pro median times in ms for ten warm views per configuration in both
run orders combined. Each view used synchronous engine readback without
desktop presentation. Refinement excludes the preview. The longest
update is the median of each view's slowest refinement step.

| Steep view | Current, 8 IDs | Selective, 8 IDs | Always wide, 8 IDs | Current, 32 IDs |
| --- | ---: | ---: | ---: | ---: |
| OpenGL refinement | 457.06 | 461.77 | 462.01 | 367.38 |
| OpenGL longest update | 140.22 | 139.79 | 140.43 | 170.29 |
| Vulkan refinement | 397.91 | 406.39 | 404.40 | 361.02 |
| Vulkan longest update | 134.24 | 140.52 | 142.05 | 127.70 |

At 32 IDs the 30 GiB close-up finished in one update. Refinement fell
from 155.73 to 143.29 ms on OpenGL and from 138.56 to 133.17 ms on
Vulkan. The three-channel front view remained within 1 ms on each API.
Both controls kept identical images.

### Interactive request limits during camera motion

A follow-up on the M5 Pro varied the number of four-ID groups allowed
per ray during interactive refinement. Blocking exports use their own
configured limit. Both tables use 3840 × 2160 engine buffers with
synchronous readback and exclude desktop presentation.

Median DVR refinement time in ms after the preview, automatic memory
budget. Each cell combines six warm views of the original pose across
ascending and descending limit sweeps. None required brick transfers.

| View | 8 IDs | 12 IDs | 16 IDs | 24 IDs | 32 IDs |
| --- | ---: | ---: | ---: | ---: | ---: |
| Three channels, steep, OpenGL | 445.0 | 474.6 | 493.2 | 355.8 | 345.1 |
| Three channels, steep, Vulkan | 385.4 | 397.2 | 397.9 | 356.8 | 346.5 |
| 30 GiB close-up, OpenGL | 154.6 | 141.6 | 141.9 | 143.3 | 141.7 |
| 30 GiB close-up, Vulkan | 136.3 | 131.7 | 131.7 | 133.0 | 132.2 |

The longest ray in the steep view requested 22 IDs. At 24 and 32 the
three channels shared one complete discovery of 2,810 bricks and took
three updates. At 8, 12 and 16 each channel needed an extra check.
Reading more groups without finishing discovery cost time on OpenGL.
The 30 GiB view needed exactly eight IDs, so even 12 removed the extra
check. Front and oblique views needed four and five IDs respectively
and finished in three updates throughout.

The median longest update in the steep view rose from 135.8 to 160.7 ms
on OpenGL at 24 IDs and fell from 135.3 to 126.5 ms on Vulkan. Vulkan
compute discovery avoided full-size ID targets at every limit. Once
each channel finished in a single draw, its accumulator storage fell
from 253.13 to 126.56 MiB. OpenGL retained two accumulators in both cases.

With a 1,680 MiB budget override both APIs used 1,024 slots per channel.
Only Vulkan enforced the residency limit. The steep view took 15 updates
at eight IDs and nine at 24 for both DVR and MIP. DVR refinement fell
from 879 to 694 ms on Vulkan and stayed near 1,150 ms on OpenGL. The
30 GiB view needed three updates throughout. These pressure checks used
two repeat views per limit in ascending order.

The motion test called the canvas cancellation method during refinement
and moved the camera 150 units. Times below run from the actual request
until the new DVR preview was ready. Each cell gives the median and
95th percentile in ms over 24 offsets spread across the first 120 ms.
A request that arrived too late to interrupt a draw still counts.

| View | 8 IDs | 24 IDs |
| --- | ---: | ---: |
| Three channels, steep, OpenGL | 68.8 / 122.0 | 62.4 / 111.7 |
| Three channels, steep, Vulkan | 73.0 / 125.1 | 76.9 / 129.5 |
| 30 GiB close-up, OpenGL | 82.2 / 131.3 | 79.7 / 131.5 |
| 30 GiB close-up, Vulkan | 86.2 / 138.4 | 88.6 / 141.8 |

Across the limit, pressure and motion tests, all 478 replacement previews
matched uninterrupted previews. All 158 warm camera returns reproduced
the same image within each configuration. With the constrained steep
view, switching from eight to 24 IDs changed 40 OpenGL and 64 Vulkan
pixels in DVR by one RGB level with unchanged alpha. MIP matched.

Keep eight IDs for interactive rendering. Moving the steep camera closer
to edge-on saturated even 32 IDs. All three limits tested took six
updates after warm-up. Median refinement over four transfer-free views
in both orders at 8 / 24 / 32 IDs was 541 / 667 / 708 ms on OpenGL and
466 / 501 / 516 ms on Vulkan. More requests helped when they eliminated
a pass, but cost time when the ray needed another pass anyway.

OpenGL previously allocated eight RGBA32UI targets before applying the
interactive limit. Requesting just two at the default saves 759.38 MiB
at 4K on a fresh pool. A capture can still grow the slot, which retains
the larger allocation until normal trimming. In 21 replays all 123
refined buffers and 51 replacement previews matched the original build.
Two pressure runs differed in how many bricks were already mapped after
cancellation. With no interruptions, both run orders matched in images,
requests and refills on both APIs.

### First-round outputs and exact request limits

On the M5 Pro at 3840 × 2160, starting OpenGL rays at zero in the shader
reduced accumulator storage from 253.13 to 126.56 MiB on a fresh pool when
each channel finished in one draw. Resumed draws still needed both targets.
Warm refinement changed little. The front view took 210.4 / 206.1 ms before
and after, and the steep view took 458.4 / 460.0 ms. Each median combines
14 transfer-free views across both orders.

Keep the conservative extra round when a ray fills its last group of IDs.
Two Vulkan compute experiments checked for a further request or tested the
exit face before advancing through the last brick. Both saved one update
on the 30 GiB close-up, but neither helped longer rays. Median DVR times
in ms under the same conditions were as follows.

| View | Current | Check next request | Test exit first |
| --- | ---: | ---: | ---: |
| 30 GiB close-up, 8 IDs | 135.1 | 131.1 | 132.7 |
| Three channels, steep, 8 IDs | 380.7 | 390.9 | 394.9 |
| Three channels, front, 8 IDs | 204.7 | 204.1 | 204.5 |
| Three channels, front, 4 IDs | 253.4 | 204.9 | 207.0 |

The four-ID control put the front view exactly at the limit. Both experiments
matched all 120 reference images, including the MIP close-up and oblique DVR.

### Traversal through a brick or empty directory

Clipping the extent to the image once per region removes a lower-bound
comparison from each discovery step. Keep the existing bounds test in the
resident sampler. Applying the same change there increased the steep-view
Vulkan raycasting batch from 327 to 335 ms in the initial trial.

At 3840 × 2160 on the M5 Pro, the table shows median time in ms for ten
warm DVR refinements per variant across both orders. OpenGL discovery
includes collection and readback on the calling thread. Vulkan discovery
is the GPU block-ID scope. Both are included in their respective totals.

| View | OpenGL discovery | OpenGL total | Vulkan discovery | Vulkan total |
| --- | ---: | ---: | ---: | ---: |
| 30 GiB close-up | 53.01 → 50.09 | 153.68 → 153.28 | 27.46 → 26.63 | 135.81 → 135.27 |
| Three channels, oblique | 29.64 → 29.17 | 182.50 → 184.35 | 13.60 → 13.34 | 179.22 → 177.69 |
| Three channels, steep | 146.43 → 143.81 | 458.79 → 458.45 | 47.97 → 45.91 | 390.95 → 387.86 |

Discovery medians fell in all six cases. Total times varied by run order,
especially on OpenGL. All 96 paired frames and paging counts matched,
as did 24 more checks with reverse traversal, MIP and explicit interpolation.
The additional Vulkan checks used a 1,680 MiB budget.

### Image edges during block discovery

Discovery and empty-space traversal now handle the upper image edge once
per block. Keep one rounded addition and one membership test per sample.
A two-step trial saved another 1.7 ms of Vulkan discovery in the close-up,
but exposes adjacent additions to reassociation. A ray grazing a face can
cross it for just one sample.

M5 Pro medians in ms over 16 warm refinements at 3840 × 2160, alternating
two poses in both build orders. Refinement excludes the moving preview.
OpenGL discovery includes collection and readback. Vulkan discovery uses
GPU timestamps from a separate run with profiling enabled.

| View | OpenGL discovery | OpenGL refinement | Vulkan discovery | Vulkan refinement |
| --- | ---: | ---: | ---: | ---: |
| 30 GiB, close DVR | 51.58 → 47.52 | 164.12 → 159.38 | 25.58 → 22.31 | 133.05 → 131.47 |
| 30 GiB, wide MIP | 14.57 → 14.09 | 38.03 → 37.35 | 8.16 → 7.22 | 29.27 → 28.02 |
| Three channels, oblique DVR | 28.09 → 27.08 | 174.38 → 174.46 | 13.27 → 11.91 | 145.89 → 143.78 |
| Three channels, steep DVR | 25.13 → 23.96 | 147.18 → 146.20 | 9.73 → 8.55 | 113.79 → 111.33 |

All 780 timed buffer pairs matched. Separate checks matched 122 ordered
request lists, 157 output images and 99 Vulkan color and depth pairs,
including stereo, 1,680 MiB pressure, raster discovery and tiled exports.
The three-channel OpenGL refinements showed no consistent speedup.

### Voxel coordinates inside a resident brick

The resident loop prepares the next voxel before it tests for completion.
After a reverse ray passes its exit, extrapolation can produce a negative
coordinate before conversion to unsigned. Bound the lookup to the exit
and retain the actual ray distance for the completion test. Reuse the scaled
position for voxel selection and interpolation. Only the integer voxel is
clamped to the last index, preserving phase one at the upper face.

In a 960 × 540 reverse MIP diagnostic at sampling rate 0.217, OpenGL and
Vulkan each marked 134,725 pixels with a coordinate at or below −1 after
the last sample. Bounding the lookup eliminated those cases. No visible
error was observed. An extra early exit in the Vulkan loop increased the
4K close-up DVR draw from 98 to 158 ms in an isolated M5 Pro trial.

Both APIs matched 199 output images and 140 ordered request lists.
Vulkan also matched 120 raw color and depth pairs. Across both execution
orders, 560 timed 4K buffers matched. Median refinement times changed by
less than 2% in either direction across the four views per API. The
OpenGL MIP close-up slowed in all four runs, from 128.97 to 130.89 ms
over 48 warm refinements per build. The steep three-channel Vulkan
view went from 114.60 to 114.29 ms with repeats. Keep the change for
the bounded coordinate conversion.

Keep the clamped voxel in the phase calculation. Snapping the absolute
position and adding a signed cache offset can change a whole texel. For
an axis of 16,777,220 voxels with 508-voxel bricks and slot zero, the
last voxel index rounds up when converted to binary32. The existing
calculation gives cache coordinate 13 at the exit. Direct translation
gives 14 on both hardware grids.

### Resolution selection and narrow MIP peaks

The OpenGL audit measures geometric sufficiency. A narrow bright structure
can still lose intensity when several voxels are averaged into a coarser
level. Test this separately against a native crop. For ISO, count only
hits accepted by the compositor after correcting opacity for sampling rate.

The M5 Pro comparison used four 2048 × 2048 × 169 regions from the
30 GiB volume at 1∶1∶20 spacing, with the centers from the fidelity
benchmark. A reconstructed near-axial perspective camera used a 45°
vertical field of view, 8% fit margin and distances of 0.6, 1 and 1.8
times the fitted distance. The reference sampled the native crop eight
times per voxel. Paged views used two samples per voxel. Scores are
mean screenshot SSIM over the four reference foreground bounds.

At 2000 × 1500, selecting the level at brick entry beat switching within
a brick in all 12 MIP views. Mean SSIM was 0.972 / 0.966 close up,
0.862 / 0.853 fitted and 0.677 / 0.637 wide. DVR was tied close up
and favored brick entry at both other distances. Keep brick-entry selection.

Separate trials scaled the footprint used for selecting levels in both
discovery and rendering. The intermediate trial used 1/√2 and the finer
trial used 1/2. Neither changed the audit footprint. One close-up needed
another round under both trials. Its MIP and DVR screenshots are included,
but single-round audit counts were unavailable.

| MIP view | Current | Intermediate | Finer |
| --- | ---: | ---: | ---: |
| 2000 × 1500, fitted | 0.862 | 0.961 | 0.994 |
| 2000 × 1500, wide | 0.677 | 0.873 | 0.881 |
| 3840 × 2160, fitted | 0.959 | 0.993 | 0.993 |
| 3840 × 2160, wide | 0.861 | 0.876 | 0.995 |

At 2000 × 1500 the mean wide-view brick demand rose from 599 to 986
and 2,228. With a second reference made by averaging 2 × 2 display
pixels from a 4000 × 3000 native render, wide-view scores were 0.766,
0.887 and 0.879. Both finer trials improved on the default. Their
relative ranking depends on the reference.

The two trials gave identical screenshots in all four fitted 4K views.
In the wide views, the finer trial reduced mean absolute intensity error
on the reference foreground from 16.22 to 1.67 on the 0–255 scale.
The intermediate trial reached 14.01.

Warm 4K MIP refinement on the first region alternated those two views.
Times in ms are medians of ten transfer-free frames per view across
forward and reverse order, excluding previews and desktop presentation.

| Backend and view | Current | Intermediate | Finer |
| --- | ---: | ---: | ---: |
| OpenGL, fitted | 107.82 | 108.63 | 108.99 |
| OpenGL, wide | 47.62 | 53.18 | 61.96 |
| Vulkan, fitted | 88.90 | 93.41 | 97.97 |
| Vulkan, wide | 14.07 | 20.36 | 33.65 |

### Distance cues, fine structures and depth selection

Keep the cubic pyramid and the existing selection threshold. MIP chooses
a maximum along each ray. Pooling maxima over XY first can raise a peak
on a neighboring ray. Dimming the final color changes neither the samples
nor the selected depth. Whether a viewer prefers that cue is a separate
question.

The M5 Pro trials used identical level-zero data with either cubic NIM
overviews or recursively pooled 2 × 2 XY maxima. In perspective, the
peak of a one-voxel line fell from 193 nearby to 83 farther away.
A 36-voxel band at the same two depths peaked at 193 and 203. Reversing
the camera reversed which copy was dim. The sampled orthographic
profiles had equal peaks at both depths. At 4.455 voxels per pixel,
the integrated line signal divided by the flat-band value averaged
1.12 voxels with cubic filtering and 3.99 with maximum pooling.
Both separated 30 of 64 line pairs in OpenGL using a 25% dip between
peaks of at least 20 on the 0–255 scale. The result depends on phase
and gap width.

In a separate OpenGL test, an opaque green slice divided two padded
microscopy crops (Zhaohu and channel one of Slice 15) at their middle Z.
Both used 1∶1∶20 spacing for comparison. Each crop had eight 1200 × 1200
views. The table counts pixels where slice visibility differed from
both native controls at two and eight samples per voxel.

| Crop | Current | XY maxima | Finer cubic |
| --- | ---: | ---: | ---: |
| Zhaohu | 280,145 | 247,083 | 68,944 |
| Slice 15 | 1,154,637 | 915,928 | 95,733 |

Maximum pooling reduced the total but more often exposed the slice where both
controls showed no green. An illustrative 35% fade applied after
selecting the native winner preserved every green mask. It sent some
intensities of one to black. These single-channel results do not
establish a preferred depth cue or cover multi-image blending.

A 4K Vulkan return to a cropped view of the original 30 GiB volume
requested 1,072, 2,232 and 4,104 bricks with current, intermediate and
finer selection. All were resident on return under automatic allocation.
At 1,680 MiB the three settings restored 146, 2,233 and 4,924 bricks
from host memory, including repeat restorations. All 24 camera returns were byte-identical
within each setting across the two budgets, views and run orders.

With a fixed 4K Vulkan camera on the uncropped volume, increasing
the selection footprint by 0.025% crossed the 2× to 4× threshold at
the entry face. In the two deliberately selected views, 355,426 and
394,829 of 8,294,400 pixels changed by more than ten intensity levels.
The same perturbation changed zero pixels in the two views just beyond
the boundary. Returning to the original camera with the original policy
reproduced all four OpenGL and Vulkan controls byte for byte.

### Thin lines and level changes

Keep adaptive cubic selection. With rays farther apart than the support
of native trilinear interpolation, entire groups of parallel lines can
fall between rays. The M5 Pro test used 48 lines per group, one voxel
wide and three Z planes deep, spaced 32 voxels apart. At intensity
192/255, both OpenGL and Vulkan lost the entire group in 16 of 32
orthographic offsets at four voxels per pixel and 24 of 32 at eight.
In perspective at eight voxels per pixel the group vanished in 18 of 32.
These counts held for all eight source alignments at both two and eight
native samples per voxel. Adaptive rendering retained a nonzero signal
from each line. At intensity 2/255 the 4× and 8× overviews already
contained zeros at the line centers. Check feature visibility alongside
similarity to a native render.

Two isolated Vulkan trials spread the 2× to 4× change over ±5% of the
threshold. One varied the threshold across an 8 × 8 pixel pattern. The
other blended aligned levels at each sample before MIP. In one fixed
4K view of the 30 GiB volume, varying only the selection footprint by
±0.0125% gave the following counts. GPU times are medians of six warm,
transfer-free frames per nearby pose across both execution orders.

| Trial | Pixels changing by >10/255 | GPU ms before / after | Bricks after |
| --- | ---: | ---: | ---: |
| Current | 357,801 | 384.8 / 362.2 | 11,183 |
| Distributed thresholds | 3,115 | 528.3 / 524.6 | 21,434 |
| Two-level blend | 2,170 | 626.7 / 640.6 | 21,569 |

Both reduced the jump but also changed pixels beyond the original
boundary. Distributed thresholds patterned uniform lines. On a 3072 × 3072
voxel crop at 1,680 MiB, five alternating views restored 720, 1,920 and
3,120 bricks respectively. Each trial matched its own automatic-budget
images. Defer both approaches given the extra paging and GPU work.

### Repeating a view after transfer-function edits

On the M5 Pro, a dense 4K view of the 30 GiB volume repeated the same
first 1,296 brick requests on every transfer-function edit. Replaying
those requests saved the first discovery pass on both backends. These
are median full-resolution rendering-engine times against `7b087e21`
at 3840 × 2160, after preview and before Qt presentation. Both execution
orders contributed eight edits each, excluding the initial load.

| Mode | OpenGL before / after (ms) | Vulkan before / after (ms) |
| --- | ---: | ---: |
| MIP | 297.90 / 200.85 | 301.22 / 266.43 |
| DVR | 393.15 / 294.96 | 372.66 / 337.60 |

The first DVR edit loaded ten more bricks in a later round in both
builds. A pan gave a stronger counterexample to inferring residency
from the first pass. All 1,328 initial requests were mapped, but the
next pass needed 29 new reads. Keep normal page fills and continuation.

All 128 paired output buffers, 137 Vulkan round records and 23 OpenGL
channel summaries matched on image and paging work. The mixed sequence
reused requests only on the four unchanged ray setups out of twelve.
The same sequence at 1,680 MiB exceeded capacity and the wider view
found 96 empty bricks. Neither control reused a list. There is no
measured gain here for camera motion.

### Vulkan paged sampling cost

Against `b05e2eec`, the M5 Pro spent most of the dense view's time
raycasting. Splitting Vulkan raster passes and timing the image-to-buffer
copy put layer copy, merge, composition, conversion and readback together
below 4 ms per MIP update. Reducing the sample rate from 2 to 0.5 cut
the Vulkan versus OpenGL draw-time gap from 93 to 23 ms.

The SDK's SPIRV-Cross translated precise subtraction, addition and
multiplication in the sampling loop into separate `optnone` helpers.
Dropping all three precision qualifiers changed all seven MIP test
images. Explicit `fma` for phase and translation kept the rounding
boundaries and avoided the helpers in the generated Metal code. Keep
normalization after translation. Verify both hardware grids again if
adding a third spacing to the shared policy.

Median 3840 × 2160 refinement time in ms for the same transfer edits,
with ordinary raster grouping and 14 transfer-free frames per configuration
across opposite orders. The last column uses separate diagnostic runs.

| Mode | OpenGL | Vulkan before | Vulkan after | Vulkan raycast GPU before / after |
| --- | ---: | ---: | ---: | ---: |
| MIP | 199.65 | 266.33 | 191.93 | 260.65 / 186.01 |
| DVR | 293.97 | 337.58 | 263.13 | 332.97 / 257.81 |

All 288 Vulkan probe hashes matched, including the deliberately unstable
controls. The 6,465,231 required relocation comparisons passed. The
packaged runner matched 77 images and 102 paging records. The installed
MoltenVK emitted the known integer-attachment warning eight times per
suite. Count the slice and volume variants separately from validation
failures.

All 108 paired Vulkan buffers and 199 paging records matched across
the 4K tests, including camera motion, sparse data, 1,680 MiB, explicit
interpolation, local MIP, ISO and X-ray. The 50-frame 4K export of
`zhaohu/test_anim.animation3d` at 5 fps repeated in opposite orders
with the default tiles. Summed tile rendering time fell from 11.14 to
9.81 s and from 11.19 to 9.53 s. Wall time without video compression fell
from 16.79 to 15.54 s and from 16.97 to 15.21 s. Each pair matched all
50 PNGs, 400 tile visits and 334 paging records. Five additional views
of the three-channel `0515_3to33` volume matched in both MIP and DVR.

### Sharing work across resident volume channels

Private Vulkan trials against `b6ad7d61` on the M5 Pro used the three-channel
`slice15_L10_Sum.lsm` at 3840 × 2160. Sharing ray positions while keeping
three R8 reads reduced median MIP time from 48.42 to 46.52 ms. At steep
angles that path took 86.12 ms versus 85.16 ms. The larger gain came from
fetching the channels together. Keep independent strict maxima, depths and
transfer functions. End a global MIP ray early only when every visible
channel has saturated.

Median rendering-engine times in ms include completion and readback.
Each pair ran in opposite orders, excluding two initial frames per run.
Motion used 38 warm frames, range edits used 24. RG8 used channels 1 and 3.

| Workload | Separate R8 | Packed |
| --- | ---: | ---: |
| Two channels, motion | 33.12 | 17.22 |
| Three channels, motion | 48.40 | 17.34 |
| Three channels, wider view at sampling rate 1 | 19.91 | 7.99 |
| Translucent MIP with an opaque slice | 55.22 | 24.00 |
| Three channels, one range edit per frame, 16 MiB uploads | 59.34 | 37.10 |
| Same edits in the wider view | 27.88 | 27.22 |

All 182 RG8 and 168 initial RGBA8 MIP buffers matched. The initial
prototype retained separate textures for slices. A second trial packed
directly into staging in sections and used one volume allocation. All
140 buffers matched with 16 or 96 MiB upload limits. Repacking on a range
edit can consume the entire gain. Visibility and transfer-function changes
alone should require no upload.

RGBA8 increased this volume from 294 to 392 MiB. One draw avoided 285 MiB
of logical channel targets at 4K. The pool may retain those targets, and
smaller views save less. The integrated path uploads whole XY planes in
batches, checks filtered format support and allocation limits, and leaves
strict residency budgets and paged images on separate textures.

Sampling the packed texture in three separate DVR draws regressed from
74.02 to 80.46 ms. One draw with independent opacity accumulation and
three stable adjacent depth comparisons (1–2, 2–3, 1–2) took 43.20 ms
against 74.79 ms in three repeated motion sequences. Keep equal depths in
channel order and apply the existing depth tolerance only during blending.

In a paired repeat of 420 frames, 16 differed with the array-based sort
inside the combined shader. All matched with the fixed comparisons. Across
the repeated tests the latter matched 1,281 frames with lookahead and
156 without. The cause of the intermittent error remains open. We saw
no such failures in the production compositor. Leave it unchanged.

#### Integrated measurements

Across real and synthetic volumes with one to five channels, the integrated
Vulkan path matched all 915 reference frames, 352 timing frames and 116
frames with edits. These include repeated poses. The table covers the
three-channel volume at 4K on the same M5 Pro, using 11 angles in both
execution orders. Medians exclude the first two frames of each run and
include rendering, completion and readback.

| Motion, sampling rate 2 | Separate R8 | Integrated | Time saved |
| --- | ---: | ---: | ---: |
| Opaque MIP | 49.03 ms | 18.40 ms | 62.5% |
| DVR | 75.77 ms | 49.33 ms | 34.9% |

A single-channel synthetic control at 2880 × 1620 stayed within 0.4%
for both modes after specializing the scalar component. With only one
channel visible in the three-channel image, MIP went from 17.26 to
17.83 ms and DVR from 26.06 to 26.96 ms. First use of another component
coincided with two longer CPU recording times. The same switches in the
reverse run were quick. With all three display ranges changing, MIP went
from 82.32 to 54.72 ms and DVR from 108.18 to 83.59 ms. This version still
uploaded the whole packed volume for one edited channel.

#### Resident range edits and upload lifetime

On the Radeon Pro 5600M, the Intel Mac handoff measured about 9% less
render time on 4K range edits by releasing the old CPU channel while
the GPU reads its replacement from staging. Apply this to resident R8
volume replacements. Keep the old packed restore source until every slab
has succeeded.

On the M5 Pro, the same 24-frame workload with a 4 GiB explicit residency
budget used separate R8 textures. In both execution orders combined,
median transfer waits fell from 2.07 to 1.13 ms for one edited channel
and 6.00 to 3.56 ms for three. Graph times went from 35.87 to 34.70 ms
and 62.08 to 61.39 ms. The three-channel gain varied by order. All 240
frames across both layouts, including validation runs, matched by index.

With the automatic budget, a separate native canvas comparison at
2560 × 1440 measured a median 44 ms to paint one range edit with separate
textures and 67 ms packed. For 20 steps at 16 ms intervals, the median
paint counts were 18 and 13 across three launches each. At 8 ms they
were 10 and 6. Recheck edit latency alongside steady rendering when
changing packed uploads.

#### Overlapping packed resident uploads

On the same M5 Pro, using alternating regions within the existing 16 MiB
staging allocation increased the 392 MiB upload from 25 to 49 submissions.
Across both execution orders the median 4K graph time fell from 30.02 to
27.77 ms for one changed channel and 45.63 to 44.69 ms for three. All 120
frames, including the validation run, matched by index. A separate trial
with two full-size slabs used twice the staging space and showed little
additional benefit.

At 2560 × 1440, three native launches per build measured 70.8 to 60.7 ms
for a single edit and 12 to 14 paints for 20 steps at 16 ms. The final
paint after the last step took 36.3 and 37.4 ms respectively. A short
stationary MIP sample showed a 2.36 ms increase with no transfers. Longer
stationary runs with 26 retained frames per mode and build measured 8.91
and 9.08 ms for MIP, 21.55 and 21.62 ms for DVR.

The same native canvas still favored separate R8 textures for single-channel
edits. Two comparisons, before and after extending parallel scaling to wider
types, each used four launches per layout in both orders with the automatic
budget. The input remained 8-bit. All 160 settled images matched by edit.

| Native canvas at 2560 × 1440 | Separate R8 | Packed RGBA8, alternating uploads |
| --- | ---: | ---: |
| Single edit to final paint | 38.54 / 43.89 ms | 59.92 / 53.80 ms |
| Paints for 20 steps at 16 ms | 17.5 / 18 | 14 / 14.5 |
| Paints for 20 steps at 8 ms | 10 | 8 |

This trial transferred 98 MiB separately or 392 MiB packed per edit. An isolated
parallel interleaving trial cut CPU packing from 7.0 to 3.1 ms, but
the upload including waits went from 12.9 to 12.3 ms. Much of that
work already overlaps the copy. Keep the serial interleaving loop.

#### Updating a single resident component

On the M5 Pro, a three-channel 1024 × 1024 × 98 LSM volume required 392 MiB
per full RGBA8 replacement. Uploading one channel to a compute shader took
98 MiB of staging traffic in 13 submissions. The shader still reads and
writes the packed image on the GPU. Its integer view preserves every other
byte. Using an ordinary sampled view for raycasting keeps the filtering
and the independent DVR integrations unchanged.

Two diagnostic trials with distinct shaders measured 129 and 176 ms to
paint the first edit when pipeline creation ran on the rendering thread.
Preparing the pipeline in the background and using a full upload meanwhile
measured 70 and 58 ms. Those trials began preparation on the first eligible
edit. Atlas now starts it during the first compatible packed upload for
each format. An edit that arrives before compilation finishes still uploads
all components. Compare initial load, first edit and subsequent edits
separately, including sessions that never edit the volume.

Four 4K animation runs per build in both orders measured the following
median render times. In each run the first edit started compilation and the
next five used compute. All 216 frames matched, including a validation run.

| Range changes | Full upload | Component updates enabled |
| --- | ---: | ---: |
| First single-channel edit | 27.49 ms | 28.72 ms |
| Following five single-channel edits | 26.84 ms | 23.73 ms |
| Three channels together | 43.33 ms | 44.56 ms |

Eight native 4K Qt launches per build measured 35.36 to 39.12 distinct
paints per second with a 16 ms edit timer and 32.94 to 36.41 with an 8 ms
timer. Rates use actual elapsed time from the first of 20 edits through
the last accepted paint. The first isolated edit in each process rose from
58.88 to 67.48 ms. All 160 settled captures matched. Keep this one-time cost
in view when evaluating the benefit for users who seldom change ranges.

A separate 4K comparison with no range edits measured moving-camera GPU
batches of 7.34 vs 7.29 ms for MIP and 19.75 vs 19.67 ms for DVR. Stationary
MIP varied across launches. Storage access and mutable image formats can
change texture placement.

### What a DVR channel represents

Packing lets one fetch supply several signals. Compositing them at each step
changes which signals obscure others. In a two-channel slab test, a front
red sample (opacity 128/255) and an opaque rear blue sample belong to one
channel. An opaque green sample in the other channel lies between them.
Both OpenGL and Vulkan returned (128, 0, 127) after integrating the channels
independently. A separate Vulkan experiment combined the signals at each
position and returned (128, 127, 0). Both methods returned blue in reverse.

For a shared medium, the experiment converted each channel opacity `a` to
optical depth `-log(1-a)`, weighted colors by optical depth, and applied
the exponential correction to the sum. Fully opaque contributors shared
the color equally and suppressed finite contributions at that position.
This is one possible convention for signals sharing a voxel.

On the same three-channel volume at 1440 × 960, 6° and sampling rate 2,
this changed 934,632 pixels from independent DVR, including 482,030 with
an RGB component change above 10 on black. Reversing channel processing
order changed one component level at one pixel. Sequential alpha compositing
at each sample changed 376,970 pixels under the same reversal. Component
maxima were order independent but can assign one marker's opacity to
another marker's color. These comparisons measure sensitivity to the model.
Keep independent DVR for existing scenes. Any shared-medium option would
need consistent semantics across channel counts, backends and paging.

### Sharing traversal across paged channels

Isolated Vulkan draws on the M5 Pro used all three channels of
`0515_3to33.nim` at 3840 × 2160 and sampling rate 2. Three views
alternated between a front view, a pan and an oblique view. Each
configuration ran in both orders. These are median times in ms from
preview to completed readback over 24 frames with no page transfers.
The separate preview took about 49 ms for MIP and 76 ms for DVR.

| Mode | Independent draws | Shared traversal, separate R8 caches | Shared traversal, RGBA8 cache |
| --- | ---: | ---: | ---: |
| Opaque MIP | 122.15 | 82.84 | 65.53 |
| DVR | 151.68 | 116.89 | 102.91 |

The shared shaders kept independent channel accumulators. The experiment
required a complete first fill for every channel, no known empty pages,
matching sampling grids and unchanged cache generations. The RGBA8 trial
also checked that all three page directories and tables matched. It built
an additional texture from the actual uploaded bricks. These timings omit
its construction. Both trials retained the original submissions and layer
copies and tested only the final buffer. A production path must preserve
valid intermediate frames and protect the participating caches together.
All 152 paired final buffers and 456 channel paging records matched,
including 32 additional comparisons with Vulkan validation enabled.

The automatic 29 × 25 × 9 grid of padded 64³ bricks needs 4,893.75 MiB for
three R8 caches or 6,525 MiB for RGBA8 at equal capacity. Raising the
first channel's display minimum to 120 made 940 of 1,273 requests empty
in that channel alone. Keep independent caches even for two or four
channels, where packing avoids padding but still couples empty-page
tracking and eviction.

#### Interactive checkpoints with separate paged caches

A second isolated experiment on the same 4K workload withheld intermediate
outputs inside each group. Times in ms start at the end of the preview.
The first two columns measure when the rendering engine had a new buffer,
excluding Qt painting. The last column measures a separate camera change
with cancellation requested about 12 ms into refinement.

| Traversal | First refinement | Final buffer | Cancellation to next preview |
| --- | ---: | ---: | ---: |
| Independent MIP | 49.99 | 121.59 | 69.41 |
| MIP sharing the last two channels | 50.46 | 101.49 | 66.56 |
| MIP sharing all three | 81.43 | 81.43 | 94.26 |
| Independent DVR | 56.99 | 153.69 | 98.51 |
| DVR sharing all three | 117.36 | 117.36 | 158.42 |

Withholding intermediates alone saved less than 3 ms. The shared
draws matched every corresponding published buffer in the validation
sequence. All 60 cancellation trials recovered the expected final image.
At a later interruption around 50 ms, even the last-pair MIP trial took
81 ms to the next preview against 64 ms independently. Keep interactive
refinement independent. A combined draw loses cancellation opportunities
and requires simultaneous protection of every participating cache. A
partial DVR merge would also need to preserve global depth ordering.

### Reusing Vulkan compute discovery under cache pressure

The compute pass reports the full set of requested IDs up to the per-ray
limit, even when only part of that set fits in memory. Share this first
list across eligible channels, then choose the fill order separately for
each channel. This also helps repeated views of a single channel.

On the same M5 Pro and 4K volume, the two panned views requested 1,273
and 1,197 bricks per channel. A 1,680 MiB residency budget allowed 1,024
slots per channel. Times below are median ms from the end of preview to
completed offscreen readback. Both execution orders excluded the first two
frames, leaving 20 samples per variant for pans and 12 for the fixed view.

| View | Previous | Reuse above capacity |
| --- | ---: | ---: |
| Three channels, panning, MIP | 280.32 | 252.46 |
| Three channels, panning, DVR | 309.11 | 280.38 |
| One visible channel, fixed view, MIP | 65.96 | 50.75 |
| Three channels, panning, MIP with automatic budget | 121.42 | 121.55 |

All 184 final buffers and 840 paging records matched the previous path.
A separate comparison against forced rediscovery matched all 351 ordered
lists across 71 frames, including truncated ray prefixes, display-range
changes and resident-first MIP fills. A wide view of the 30 GiB volume
requested 4,301 bricks for 1,024 slots and required seven rounds in
both MIP and DVR.

## Release checks

For a release or change to backend selection, compare Vulkan and OpenGL on the primary development machine at
equal output quality. Use PPLL for the main Vulkan transparency workload and include a common method for
direct comparisons. Cover interactive use and exports, local and remote sources, GPU-fit and paged images,
dense and sparse data, slices, MIP, DVR, geometry, stereo, clipping and constrained budgets.

Compare cold and warm runs. Use deterministic hashes within a backend where applicable, explicit tolerances
across backends, plus depth and picking checks. Report median and p95 time to first paint, first detail,
convergence and cancellation alongside memory, transfer bytes and queue waits.

The primary-machine results favor Vulkan at startup. Keep saved backend choices and command-line
overrides. On the M5 Pro, frames 75–124 of `test.animation3d` at 25 fps and 3840 × 2160 matched
explicit Vulkan across the MIP-to-DVR transition. With either the driver or loader unavailable,
ordinary scene and animation exports matched explicit OpenGL. Vulkan-specific requests failed
cleanly.
