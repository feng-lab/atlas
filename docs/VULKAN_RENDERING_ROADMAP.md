# Vulkan rendering roadmap

Atlas should show a useful preview quickly, refine every requested region and export a complete image even when the
volume exceeds device memory. Keep OpenGL as the reference for camera behavior, clipping, depth, picking and final color.
Each item below can be reviewed and tested separately. Update the checklist and record the evidence as each change lands.

See [image paging](Atlas_Image_Paging_and_Progressive_Rendering.md) for the rendering loop,
[multi-device rendering](VULKAN_MULTI_GPU_DESIGN.md) for tile ownership and the
[developer guide](DEVELOPER_GUIDE.md) for the frame and resource contracts.

## 1. Correctness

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
- [ ] **Next — distinguish a completed capture from a stopped refinement.** Track the outcome for the
  current eye, channel and revision in the shared image renderer. Progress is a UI estimate. Only a confirmed final round and
  successful page fills may validate the result. An image cache with free slots can still exhaust its page tables.
  Preserve an interactive preview on interruption. A strict export that reaches its configured limit with unfinished
  rays must report the failure and leave no new partial output. Completion on the last allowed round must succeed.
  Check `Z3DImgRaycasterRenderer`, `Z3DImgSliceRenderer`, both Vulkan image pipeline contexts, `Z3DImgFilter` and
  `Z3DRenderingEngine`. Exercise both backends, sparse page tables, multiple channels, stereo, cancellation and retry,
  resizing and tiled assembly. Keep slice discovery and drawing independent of the volume round budget.
- [ ] **Isolate cross-device differences in mixed volume and slice output.** Each adapter reproduces its own
  constrained reference. Volume-only and Z-slice-only renders agree across adapters within one RGB level.
  In the combined scene, 77,768 of 1,228,800 pixels differed by more than ten levels in at least one channel.
  The difference also occurs with the original shaders and a constrained cache. Compare per-layer depth and
  color before compositing, then check the combined output and tile edges on each worker.
- [ ] **Verify converted page identity.** Warm a paged 16-bit gradient at display range A. Switch to B, revisit warm
  and unseen bricks, evict them and compare slice and volume output with a fresh B render. The host shadow lookup in
  `ZVulkanPagedImageBlockUploader` precedes the range-aware source cache. If stale pages are reproduced, key converted
  bytes by content and conversion revision independently of camera and mapping generations.
- [ ] **Check Vulkan capabilities on each adapter.** Verify the complete bindless layout, including immutable samplers,
  against device support in `ZVulkanContext` and `ZVulkanDevice`. The validation layer reported 2,051 descriptors
  against a 1,212 per-set limit on the local discrete MoltenVK device. Reproduce with the Khronos validation layer
  enabled for `ZVulkanDeviceSupportTest.VulkanIcdStartupSmoke` and check for `VUID-vkCreateDescriptorSetLayout-support-09582`.
  Cover reduced capacities and unsupported layouts. Separately investigate the integer-attachment blend diagnostic
  with blending disabled.

### Reproducing the paging failures

With a Release build and a configured Vulkan ICD, run the GPU regression from the repository root. Repeat for each
adapter using `--atlas_vk_device_index=N`. The original shaders returned only 16 of 1,040 expected IDs across the
two groups on both a Radeon Pro 5600M and an Intel UHD Graphics 630. The corrected shaders returned all 1,040.

```sh
ATLAS_ENABLE_VULKAN_SMOKE_TEST=1 build/Release/zvulkantileworkerpooltest \
  --gtest_filter='ZVulkanBlockIdCompactionTest.*'
```

To test cache sizing, use a paged volume with a known nonempty result. Set `SCENE` to the scene path and
`GPU` to the adapter index. Run with default budgets, then add `--extra-arg=--atlas_vk_residency_budget_bytes=1761607680`
for a constrained reference. Compare the reported grid, preview scale, allocation diagnostics and decoded pixels.
Repeat with a slice alone and with both the volume and slice visible.

```sh
python3 util/benchmark/export_scene_animation_stability.py \
  --backend vulkan --scene "$SCENE" --scene-runs 1 \
  --scene-width 1280 --scene-height 960 --output-root "$(mktemp -d)" \
  --vulkan-perf-mode light --extra-arg=--v=1 --extra-arg=--atlas_vk_device_index="$GPU"
```

For a capture completion check, set `SCENE` to a paged scene that needs two rounds at the selected budget. The reference run
used `testscene6.scene` at 2,560 × 1,920 with 1,680 MiB. The first tile needed 1,672 blocks for 1,024 cache slots.
The one-round export incorrectly succeeded and differed from the converged image in 27.39% of RGB pixels.
The two-round and 100-round PNGs were byte-identical. Confirm the pressure condition in the paging log on other
devices. Run each limit separately so an expected failure cannot hide the successful cases.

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

- [ ] **Measure the whole paging interval.** In `ZVulkanFrameExecutor` and `Z3DPerfCollector`, separate immediate
  submissions, waits, bytes and batch sizes from frame submissions. Record demand, empty pages, host hits, source
  reads, retries and committed pages by revision. At 1,280 × 960 the reference scene requested 432 blocks, including
  53 empty ones. The remaining 379 uploads plus two metadata transfers caused 381 immediate waits. The median wait
  total was 255 ms within a 642 ms paging interval over three diagnostic runs. These timings overlap.
- [ ] **Batch ready bricks.** In `ZVulkanPagedImageBlockUploader` and `ZVulkanTexture`, stage a contiguous prefix
  of ready requests in deterministic order. Use aligned offsets, disjoint destinations, multiple copy regions and
  one transition pair per affected image. Split on staging capacity or slot reuse. Wait once per batch initially.
  Keep staging data and pins alive through the fence. Publish full page metadata only after the matching content
  succeeds. Preserve deterministic commits (`a166d65a`) and full generation refresh (`83db2b28`).
- [ ] **Overlap source reads.** Prepare immutable data off-thread. Commit slots and record GPU work on the owning
  render thread. Discard stale publications while retaining reusable content. Test cancellation midway through
  multiple batches, eviction, read failures and a rapid pan back to a previously visible region.

## 3. Bound memory and feedback bandwidth

- [ ] Measure the combined working set across channels, page metadata, scratch images and staging after initial
  grid selection. Track unique host bytes retained by both shadows and `ZImgRegionCache`. Measure resident
  memory, evictions and rereads while panning through disjoint regions.
  Protect pinned pages and sole recovery copies.
- [ ] Derive one shared block-ID plan for slices and volumes. Include traversal, active shader outputs, scratch
  leases, ID bounds, dispatch and readback. Specialize the two-attachment interactive path as a unit. Reducing
  the lease alone leaves unmatched fragment outputs. At 4K, two RGBA32UI attachments hold 253 MiB and eight hold
  1,013 MiB before allocation overhead. Keep full export quality and verify eventual convergence.
- [ ] Bound the unique list by the smaller of the domain and active pixel lanes using checked 64-bit arithmetic.
  Keep the bitset until an exact replacement is validated. Account for per-slice buffers, duplicate raw appends,
  storage range and dispatch limits. The optional raw append methods currently share one attachment's capacity
  across all active attachments. Stress multiple full attachments, split or replay on overflow and verify against
  dense readback.

## 4. Reduce interaction latency and clarify ownership

- [ ] Follow one revision from input through submission, fence, accepted readback, Qt conversion and first paint.
  Record actual monotonic timestamps, stream trace records and keep uncalibrated GPU clocks separate. Track
  superseded work. In `Z3DRendererVulkanBackend`, grow only the chosen idle readback slot. Retire it after both
  GPU and consumer completion. In `Z3DCanvas`, test taking an immutable lease under a short lock and converting
  outside it on the UI thread.
- [ ] Keep `ZVulkanLinearScript` ordered. Describe node reads, writes, attachment load/store operations, lifetimes,
  pre-record needs and host dependencies. Dump submission boundaries and their reasons before coalescing compatible
  work. Preserve descriptor safety, cancellation, secondary-buffer retirement and device failure handling.
- [ ] Measure time spent preparing worker snapshots and waiting for the slowest lane in `ZVulkanTileWorkerPool`.
  Reuse unchanged preparation and evaluate independent progress per lane. Preserve fixed gesture regions,
  guard pixels, canonical input, picking ownership and single-device recovery.

## 5. Profile other workloads before specializing

- [ ] Check required geometry upload failures under pressure. An accepted export must include every required draw.
  For streamed meshes, separate immutable row payload identity from the visibility and picking lists. Measure
  re-upload bytes after a localized edit. Compare dual depth peeling chunk sizes by depth complexity and profile
  the PPLL prefix-sum readback. Preserve exact transparency and allocation checks.
- [ ] Compare compute-based discovery against the specialized raster path. Preserve ray setup, clipping, sampling
  phase, depth, level selection and resume position. Test conservative empty-space skipping at brick boundaries
  and after transfer-function edits. Evaluate prefetch only when demand work and eviction safety are protected.

## Release checks

Compare cold and warm runs at equal output quality. Use deterministic hashes within a backend where applicable,
explicit tolerances across backends, plus depth and picking checks. Report median and p95 time to first paint,
first detail, convergence and cancellation alongside memory, transfer bytes and queue waits. Include discrete,
integrated and Apple Silicon devices, local and remote sources, GPU-fit and paged images, dense and sparse data,
slices, MIP, DVR, geometry, stereo, clipping and constrained budgets before changing the default backend.
