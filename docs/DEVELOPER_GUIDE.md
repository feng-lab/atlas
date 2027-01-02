# Atlas Developer Guide

## Local development

Start with the [platform prerequisites](../readme.md#installation), initialize the submodules and build
the external libraries. Run the commands below from the repository root with your Python environment active.

**First build**

- Install the Qt Installer Framework under the same Qt root as the SDK. Even local CMake configuration
  checks for `<Qt>/Tools/QtInstallerFramework/<version>/bin` in [AtlasHostSdk.cmake](../src/cmake/AtlasHostSdk.cmake).
- If a dependency build fails, fix the problem and resume with
  `python util/build_ext_libs.py all --start-from <library>` at the earliest affected library.
  Running `python util/build_ext_libs.py all` without `--start-from` removes the existing `src/3rdparty/build` directory.
- For a direct CMake build, run `python util/download_atlas_runtime_assets.py` to fetch the Java bridge
  and `python util/download_atlas_test_data.py` to populate the test fixtures.

Configure with `cmake --preset Release` on macOS or Linux, or `cmake --preset windows-clang-cl-release`
on Windows. On Linux, set `CC` and `CXX` to the same Clang version used for the external libraries
before configuring. Both [presets](../CMakePresets.json) use `build/Release`.

**Build and test after editing**

```sh
cmake --build build/Release
ctest --test-dir build/Release --output-on-failure
```

Run the `Atlas` target from your IDE. On macOS, you can also launch it with
`open build/Release/src/atlas/Atlas.app`. The Vulkan backend requires a Vulkan 1.3 driver.

- Keep `ATLAS_DEBUG_VERSION=ON` for faster incremental links. This keeps Release optimization and
  debug symbols while disabling link-time optimization.
- For Eigen matrix types, include [zeigencore.h](../src/img/zeigencore.h). It selects the correct
  LAPACKE settings for each architecture. Include `zeigenutils.h` or a solver module such as
  `<Eigen/LU>` only where you use it. Pulling `<Eigen/Dense>` into a shared header makes every
  file that includes it compile the QR solver code on LAPACKE builds.

**Source layout**

- `src/atlas/` — UI, rendering engine, filters and views
- `src/img/` — image I/O and processing
- `test/` — C++ tests and benchmarks
- `docs/` — documentation
- `util/` — build scripts

ROI Mask Import

- The mask-image-to-ROI path is configured through `ZMaskToROIOptions` and implemented in `src/atlas/zregionontology.cpp`
  (`binaryImgToROI`). GUI import uses `ZMaskToROIImportDialog`; non-UI callers must pass the same options directly.
- Polygon output uses OpenCV contour extraction followed by `approxPolyDP` with the user-visible pixel tolerance.
- Adaptive spline output keeps Atlas' natural-spline editing model. Dense contour points are converted into spline knots by
  adaptive refinement: fit the existing natural cubic spline, measure bidirectional boundary error against the dense contour,
  insert the worst offending contour point, and repeat until the requested tolerance is met or the selected fallback policy
  applies. The default fallback keeps the best spline because mask import is primarily an editable starting point for noisy
  segmentation.
- Sampled spline output preserves the historical quick fixed-stride behavior. It uses the configurable sampled target point
  count and maximum contour-point spacing; defaults match the previous constants (`20` and `30`).
- Do not add hidden fixed point-count sampling or hidden caps outside the explicit sampled-spline mode. If a smoothing
  constraint such as minimum knot spacing prevents the requested tolerance, the converter must follow the explicit fallback
  policy instead of silently accepting a wrong ROI.

Key References

- Image Paging & Progressive Rendering: [Atlas_Image_Paging_and_Progressive_Rendering.md](Atlas_Image_Paging_and_Progressive_Rendering.md)
- [Vulkan rendering roadmap](VULKAN_RENDERING_ROADMAP.md) tracks the next correctness, performance and architecture changes and how to verify each one.
- Vulkan Multi-Device Rendering Design: [VULKAN_MULTI_GPU_DESIGN.md](VULKAN_MULTI_GPU_DESIGN.md)
- [Agent tools](AGENTS_GUIDE.md) and [migration to portable skills](AGENT_ROADMAP.md)

Volume Ray Setup

- OpenGL and Vulkan reconstruct volume rays from full-frame pixel coordinates by default on every
  platform. This keeps the ray for a given pixel independent of how the frame is divided for export.
  It also avoids two RGBA32F surfaces (253.125 MiB at 3840 × 2160).
  Use `--atlas_volume_rendering_analytic_ray_setup=false` to compare with rasterized entry and exit textures.
- `Z3DAnalyticRaySetup::setView()` builds two affine maps from full-frame pixel coordinates to the near and far
  planes in texture space. It uses the camera's eye depths directly to avoid dividing by a near-zero homogeneous
  coordinate at the far plane. The shader maps each fragment center through the target scale and signed tile
  origin before evaluating both maps. Paged rays use the same full-frame pixel footprint for level selection.
  The shader intersects the ray with the local-cut texture-space box and clips the interval against the active
  global XYZ cut planes transformed into texture space.
  OpenGL uploads these planes as one array because `Z3DShaderProgram` caches only the base uniform name.
  Both paged and non-paged volume raycasters use the resulting segment.
- Keep the ray arithmetic in `analytic_ray_segment.glslinc` shared across both backends. For GLSL 4.00
  and later, multiply the X column first, accumulate the Y term with `fma`, then add the translation
  last. The `precise` qualifier preserves the order near grazing intersections. GLSL 3.30 uses the same
  grouping without those guarantees. After all cuts, use the exact box coordinate for each face that
  determines the final entry or exit time, including ties at corners. A closer camera or global cut
  keeps its own endpoint. Reconstructing a limiting coordinate by interpolation can move a sample
  across a brick boundary and change the resolution selected for the rest of that brick.
- Both ray paths use the camera projection for depth and pixel size. Orthographic depth is linear in
  eye Z and the pixel footprint stays constant. Perspective depth uses reciprocal eye Z and the
  footprint grows with distance. Keep `z3dvolumeprojection.h` and `volume_projection.glslinc` in sync.
  Exclude hidden, unselected animation paths from the initial bounds so a camera key behind the near
  plane cannot change the orthographic field of view.
- A reflected model needs outward faces before clipping the rasterized cube. A zero scale on a
  volume axis suspends rendering until the volume has a valid transform again.
- The independent experiment `--atlas_volume_rendering_sample_lod_transitions=true` changes **when** a
  paged ray moves to a coarser level. By default Atlas checks the projected pixel footprint at block entry.
  If a sampling loop ends inside that block, keep its level until the ray crosses a block boundary.
  Otherwise the draw can request a level that discovery skipped.
  The experiment computes the next crossing once per level and changes level before the first sample at or
  beyond it. Discovery, sampling, empty-space skips and resumed rays use the same test. A crossing exactly
  at the ray end counts if a sample lands there. A flat footprint never crosses a larger threshold.
  Earlier transitions can change which intensity peak wins and what appears in front of a slice.
  Leave this flag off to retain fine detail through the current block and when comparing ray setup methods.
- The legacy clipped-mesh fallback now passes mesh point attributes through `vtkClipClosedSurface` and only falls back to Atlas' geometric rematch if VTK returns incomplete point data. This avoids rebuilding clipped 3D texture coordinates from epsilon-based vertex/triangle searches in the common case.

Tracing (Seeded + Auto)

- User-facing workflow documentation lives in `docs/USER_GUIDE.md`:
  - “Interactive Tracing” (2D + 3D): section 5.7
  - “Automatic Tracing and Background Tasks”: section 5.8
- Keep references out of candidate generation during tracing benchmarks. Review connectivity,
  branch placement and widths separately using the [tracing evaluation protocol](TRACING_STUDIES.md#branches-with-different-terminal-extents).
- Core tracing algorithms are implemented in `src/img/` and integrated into the app UI in `src/atlas/`.

Linear Assignment Solver

- Implementation: `src/img/zlinearassignment.*`.
- Dense C++ API: `solveLinearAssignment(...)` accepts row-major spans or pointer/stride input and supports rectangular
  matrices. `double` input is the zero-copy fast path; arithmetic vector/span overloads copy to `double` for convenience.
  Use `ZLinearAssignmentOptions` for minimization/maximization and optional minimization `costLimit`; the limit is inclusive,
  so assignments whose individual cost equals it remain eligible.
- Sparse C++ API: `solveLinearAssignmentCsr(...)` accepts square or rectangular CSR through
  `ZLinearAssignmentCsrView`. Rectangular sparse input follows the dense API convention: it matches
  `min(rows, cols)` pairs when feasible and leaves extra rows or columns as `-1` in the result vectors. The core view uses
  `int32_t` indices and `double` costs; overloads accept other integral index arrays and arithmetic cost arrays by checked
  conversion. CSR costs must be finite; omit forbidden edges instead of storing infinities. Assignment result vectors use
  `int32_t`; dimensions or converted CSR indices larger than that range fail fast.
- Python API: `linear_assignment`, `linear_assignment_csr`, and `LinearAssignmentResult`. The binding accepts read-only CPU
  `nb::ndarray` inputs from supported array frameworks, converts real numeric cost dtypes to `float64`, converts numeric CSR
  index dtypes to `int32` with finite/integer/range checks for floating-point index arrays, returns `int32` index arrays, and
  avoids conversion copies only for directly usable contiguous `float64` cost data and `int32` CSR indices. It releases the
  GIL while solving.
- Tests: `test/zlinearassignmenttest.cpp`. Benchmark entry: `zbenchmark --benchmark_filter=linearAssignment`; pass
  `--atlas_linear_assignment_large_benchmark=true` to include the guarded 12000-row and dense-ish sparse CSR cases.

Entry Points

- CLI:
  - Atlas routes `--command` to the migrated runner in `src/img/zrunneutucommand2.*` (type-safe config parsing via `boost::json`).
  - Headless 3D export modes live in `src/atlas/zrunexport3danimation.*` and `src/atlas/zrunexport3dscene.*`.
    - `--run_export_3d_animation` exports a frame sequence / video from a `.animation3d`.
    - `--run_export_3d_scene` exports a single image from a `.scene` after restoring its 3D settings.
    - For image sequences, `ZImgSource` writes the concatenation dimension as `catDim`. Readers prefer this key,
      accept `CatDim`, `catDimension` and `CatDimension` in that order, and default to Z when the key is absent.
    - `--atlas_vk_multi_device_tile_worker_indices=0,1,...` configures a canonical engine's private Vulkan worker pool.
      For a Vulkan 3D canvas, a nonempty preference-sorted list is normalized by prepending the independently selected
      canonical device when it is absent; a list that already contains it keeps its order. The resulting set assigns one
      stable interactive region to each participant and must contain at least two distinct compatible devices. An empty list
      retains direct rendering. Generic and headless fixed-capture configuration keeps the supplied set exact, and headless
      animation export keeps its separate process/frame-range path.
    - Both runners treat export/rendering errors as fatal in CLI mode: they log the error, cancel active work, and return a
      non-zero exit code so automation does not report a false success. Invalid tile-worker selection and tile-batch
      failures are also fatal.
    - Both modes share the core output-path and size flags (`--filename`, `--output_filename`, `--output_width`,
      `--output_height`, `--overwrite`, `--limit_memory_usage_in_gb_to`) so benchmark scripts can swap between them
      without reshaping the command line.
    - When `--output_tile_size` / `--output_tile_border` are supplied explicitly, both runners honor those shared
      tiled-export settings; otherwise scene export keeps its built-in still-image tile defaults.
    - Animation rendering workers inherit the supervisor's volume round limit, image block size, block-ID
      discovery and compaction settings, Vulkan upload policy and residency limits.
      `ZRunExport3DAnimation::workerPagingArguments` serializes ratios and 64-bit byte counts without rounding.
  - The `--trace` and `--auto_trace` subcommands use the `src/img/zneutube*` tracing stack.
  - The migrated trace CLI supports explicit tracing-selection arguments that bypass UI state:
    - `--channel <0-based>`
    - `--time <0-based>`
    - `--z_to_xy_ratio <v>` / `--zscale <v>`
    - `--downsample <x> <y> <z>` / `--intv <x> <y> <z>`
    - `--blocked` for the blocked large-image worker
  - Dense CLI trace writes a final SWC to `-o <path>`. Blocked CLI trace treats `-o <path>` as the session directory
    and writes `manifest.json`, immutable per-commit checkpoints under `blocks/`, the rolling `result_tracing.swc`,
    the final `result.swc`, and `log.txt`.
  - Dense CLI auto trace now goes through `ZNeutubeAutoTraceProcess`, matching the GUI worker contract for downsampled
    signal loading and SWC rescaling.
  - Blocked CLI trace sets `signal_downsample_ratio` on `ZNeutubeBlockedAutoTraceProcess` and uses direct
    `ZImgSource(path, region)` loads with explicit x/y/z downsample ratios so the CLI and GUI blocked workers share the
    same tracing voxel-space semantics.
- Seeded trace (interactive-like, single seed):
  - Core API (in-memory, file-free): `nim::traceSeedNewSwcLegacyLike(...)` and `nim::traceSeedIntoHostSwcLegacyLike(...)`
    (`src/img/zneutubetraceinteractive.*`).
  - Take the GUI host snapshot when tracing starts. Apply the result only while the source and writable
    host revision still match and the task has not been cancelled.
  - Share the tracing implementation between the [standalone skill](../.agents/skills/atlas-tracing/SKILL.md)
    and [Python tools](../python/atlas_agent/README.md#trace-neurons-with-an-existing-agent).
    Keep inspection of saved projects independent of chat clients, model credentials and the running GUI.
  - Keep durable SWC checkpoints, evidence and review decisions in the
    [Python tracing session](../python/atlas_agent/README.md#persistent-tracing-sessions).
    Treat live object IDs, revisions and proposal tokens as local to the running server.
    Recover earlier checkpoints on a separate branch. Use native Atlas captures for
    source images and geometry. The client compares depths from verified voxel blocks
    and assembles reports from the captures. Keep private capture presets optional.
    Package the scene client so agents can discover and use live controls directly.
    Pin trial comparisons and edits to the originating snapshot. Preserve native samples and
    the reviewer's chosen interval and direction when attaching part of an independent fit.
    Keep image evidence separate from geometric correspondence. See the
    [tracing development workflow](TRACING_ROADMAP.md#how-we-develop-tracing).
  - Keep [Scene RPC](SCENE_SERVER.md#interactive-neuron-tracing) a wrapper. Validate requests and safe voxel access,
    bind work to the source and document revision, then return the shared implementation's result.
    Keep fitting, attachment, resampling and edits in the ordinary tracer and editor. Keep choices between
    competing hypotheses in the reviewing client. A fitted SWC tip can extend past the last voxel center.
    A fit-only request stops before growth. Full previews run against a snapshot and store the resulting
    branch with its source and host revision so acceptance can apply the reviewed geometry without refitting.
    Read-only evaluations leave proposal batches alone. Duplicate SWCs share the image and have distinct
    packs and undo histories. Keep edits on the UI thread and validate both revisions for branch copies.
    Pinned extensions share the smart tracer's smoothing and resampling.
    Preserve the reviewed target through both steps and keep the existing parent
    fixed. A valid fit can still follow a neighboring branch or cross a gap.
    For numerical inspection, acquire the source and its read guard on the UI thread. Keep both
    alive for the entire worker-side voxel stream, including when the image closes mid-read.
    [Connection inspection](../python/atlas_agent/README.md#check-whether-a-weak-join-follows-a-bend)
    uses fixed endpoints and raw intensities. Keep numerical searches read-only
    and independent of the fitter's access to the full image. A continuous voxel
    path can pass through another fiber, so preserve competing attachments.
    [Section peaks](../python/atlas_agent/README.md#find-competing-peaks-in-a-section)
    are measurements on the sampled plane. Keep their indices paired with
    the section's XYZ grid. [Shell peaks](../python/atlas_agent/README.md#look-for-branches-around-a-point)
    use the same prominence rule on a connected surface in physical space.
    Preserve adjacency across seams and treat missing samples as escapes.
    A strong peak alone cannot assign a branch.
    [Transverse profiles](../python/atlas_agent/README.md#inspect-widths-on-a-fixed-path)
    share the section tangent in physical space. Keep the lateral diameter in XY
    and return the two edge distances independently. Missing data must never
    masquerade as an intensity edge or silently change the SWC.
    [Path comparisons](../python/atlas_agent/README.md#compare-independent-paths)
    use sampling to propose ordered matches. Check both paths at every original
    bend and radius change inside each match before reporting its bounds.
    For reviewed additions, resolve existing parents against the pinned revision and new parents
    against earlier entries in the same batch. Validate all links before creating an undo step.
    [Offline reviews](../python/atlas_agent/README.md#review-alternative-connections) compare each
    alternative with the same frozen recommendation. Node indices can change on reimport. Check
    directed links by endpoint coordinates, radii and types, including multiplicity. Keep human
    comparisons separate from the candidate choices.
  - `zToXYRatio = voxelSizeZ / voxelSizeXY` is explicit at the tracing API boundary. Entry points decide it once; the
    tracing stack then passes that value through consistently instead of recomputing anisotropy from signal metadata in
    inner loops.
  - neuTube tracing keeps locseg positions in isotropized trace space: callers multiply
    input seed/click `z` by `zToXYRatio` when creating locseg geometry, while sampling and mask queries divide by
    `zToXYRatio` to get back to image voxels.
    Evaluate each knot and its tapered radius on the fitted segment before converting the center back to voxels.
    The radius already uses XY units. Preserve the sign of the shaft's Z direction on both sides of the seed.
    Independent scaled trials divide XY, the starting radius and the Z/XY ratio by the same
    factor. Map fractional sample positions to the original voxels before interpolation and
    convert XY and radius back once on output. Keep host masking in native coordinates.
    For seed-relative trials subtract the integer voxel anchor before scaling.
    Keep signed bounds and compute interpolation fractions locally. Apply the
    anchor only to integer voxel indices and returned positions.
  - Legacy workspace fields named `resolution` remain in a few tracing ports (`TraceWorkspace`, connection-test
    workspace, stack-graph workspace), but in the migrated tracing stack they are not generic voxel-metadata storage.
    They are explicit normalized step-length metrics, usually `{1, 1, zToXYRatio}`, used by specific legacy branches
    that need relative Z-vs-XY spacing. `TraceWorkspace::resolution` is especially important: leaving it unset still
    has distinct legacy semantics, so callers must not populate it blindly.
  - `ZSwcSpatialIndex` stores SWC primitives in image-space coordinates and applies `zToXYRatio` only as the anisotropic
    hit-test metric. `ZSwcGeometryMaskVolume` adapts that index to tracing code: callers can query either in raw
    image-space voxels or in the older legacy mask-space convention where `z` was already multiplied by `zToXYRatio`.
  - Whole-volume auto tracing can use the spatial index instead of a dense traced-region mask during the main
    multi-seed tracing loop, but it is gated by both:
    - `--atlas_trace_use_swc_geometry_mask` (shared switch; also used by interactive tracing), and
    - `--atlas_autotrace_use_swc_geometry_mask` (auto-trace-only switch; defaults to `false` because geometry-mask mode is
      currently slower in in-memory auto tracing).
    The inserted primitives represent the same swelled traced-exclusion envelope the legacy dense mask uses
    (`sratio=1.5`, `sdiff=0`, `slimit=3`) rather than the raw locseg centerline geometry. The legacy recovery stage still
    materializes a dense binary trace mask because its z-dilate/subtract workflow is volume-based.
  - These functions support two signal backends:
    - `const ZImg&` (fast path for in-memory images; avoids virtual sampling in hot loops).
    - `const ZVoxelVolume&` (random-access virtual volume; used for disk-cached images and future paging work).
- Auto trace (whole neuron, no explicit seed click):
  - Core algorithm: `nim::traceNeuronAutoLegacyLike(...)` (`src/img/zneutubetraceauto.*`).
  - Process wrapper for UI + Python: `nim::ZNeutubeAutoTraceProcess` (`src/img/zneutubeautotraceprocess.*`) which plugs into
    the shared image-processing/background-task framework.

GUI Integration

- Shared state:
  - `ZTraceSettings` (`src/atlas/ztracesettings.*`) stores the trace source (image/channel/time), SWC target mapping,
    and a per-image/channel `zToXYRatio` override (initialized to `1.0` by default for new selections; users can disable it
    in the UI to fall back to metadata-derived values).
  - `ZTraceSettingsWidget` (`src/atlas/ztracesettingswidget.*`) exposes this state in a dock panel shared by the 2D and
    3D windows, including the derived/override/effective `zToXYRatio` UI for interactive tracing.
  - `ZAutoTraceDialog` (`src/atlas/zautotracedialog.*`) mirrors the same `zToXYRatio` override model for auto tracing, but
    blocked-session resume always locks the effective value to the session manifest.
- 2D trace click workflow:
  - Left-click trace menu is built in `ZGraphicsScene` and delegates view-specific actions through `ZView`/`ZImgView`
    (`src/atlas/zgraphicsscene.cpp`, `src/atlas/zimgview.cpp`).
- 3D trace click workflow:
  - Left-click trace is handled in the 3D canvas/view layer and uses image-volume picking to determine the seed location
    (`src/atlas/z3dcanvas.*`, `src/atlas/z3dimgfilter.*`).
  - For [tracing over RPC](SCENE_SERVER.md#interactive-neuron-tracing), capture the ray setup on
    the render thread with the screenshot. Picks use that snapshot even after a view change.
    Validate the source and proposal on the document thread, then read voxels and draw slab
    overlays on the RPC worker. Keep a proposed branch separate from the live SWC until commit.
- SWC editing:
  - Keep node selection and deletion ordered on the document thread. A pick refers to one entry
    in the rendered tree revision. Discard stale picks after edits or undo. Unsaved nodes can share
    an ID, and rebuilding the node array can reuse an address for a different node.
  - Aliases share the tree and selection. Each view owns its editing mode and coordinate transform.
    End persistent edits on the old view before changing the context menu target to another view.
  - Build 3D drawing data as each mode needs it. Invalidate every prepared mode and its picking
    tokens when the tree changes. Only Sphere mode picks individual nodes. Connecting lines and
    Normal mode spheres pick the tree, including isolated roots. Compare resolved picks across
    renders because token colors depend on registration order.
  - The SWC node context menu is built from `ZSwcPack` and shared between 2D and 3D views, with view-specific wrappers as needed
    (`src/atlas/zswcpack.*`, `src/atlas/zswcfilter.*`, `src/atlas/z3dcanvas.*`).

Background Tasks and Cancellation

- Long-running operations (including Auto Trace) run as background tasks so the UI stays responsive:
  - Task management: `ZBackgroundTaskManager` (`src/atlas/zbackgroundtaskmanager.*`)
  - UI: `ZBackgroundTaskManagerWidget` (`src/atlas/zbackgroundtaskmanagerwidget.*`)
  - Application shutdown prompt: `ZDoc::canClose(...)` owns the close-time unsaved-change prompt,
    background-task prompt, and shutdown drain so the main window does not need direct
    task-manager logic.
- Atlas-owned user-facing background jobs default to `nim::getAtlasBackgroundExecutor()`, a dedicated `folly::CPUThreadPoolExecutor`
  sized from `folly::available_concurrency()` with a one-worker minimum, keeping Atlas background work isolated from unrelated
  uses of `folly::getGlobalCPUExecutor()`.
  - Trade-off: this isolation means Atlas' background pool can coexist with Folly's immutable global CPU executor, so CPU-bound workloads may run with more total worker threads in the process than before. Use the Atlas pool for user-facing/background-job isolation.
- Cancellation is threaded through tracing code using `folly::CancellationToken` and checked at safe points (see `maybeCancel(...)` in
  `src/img/zcancellation.*` and the tracing loops in `src/img/zneutubetrace*.cpp`).
  - Auto-trace seed sorting now prepares per-seed fits with a bounded rolling window on `folly::getGlobalCPUExecutor()`, then
    commits the results by descending score by default so overlap suppression favors stronger local fits while cancellation
    remains responsive without fixed batch barriers. The max in-flight prepare count is tunable via
    `--atlas_autotrace_seed_sort_precompute_window_size` (default `0`, meaning "use the global CPU executor's thread count"), and
    parity tests can restore the original-order commit behavior with `--atlas_autotrace_seed_sort_commit_by_score=false`.

Logging and Debugging

- Tracing emits high-level stage logs via `LOG(INFO)` and optional detailed progress via `VLOG(1)`/`VLOG(2)` (see `src/img/zlog.*`).
  - Run with `--v=1` to see stage/progress logs (seed sorting progress, per-stage Auto Trace logs, etc.).
  - Run with `--v=2` for per-seed details (useful when diagnosing “stuck” traces).
- `fmt` is Atlas' canonical custom-formatting surface. When an Atlas-owned type must work with stream-shaped Abseil
  logging or `CHECK` diagnostics, add `AbslStringify` as a thin adapter that delegates to the existing fmt formatter;
  do not add new `std::ostream` overloads for logging support.

Testing

- The main A/B regression test harness for tracing is `zneutubecommand2paritytest` (`test/zneutubecommand2paritytest.cpp`).
  - It compares Atlas’ tracing outputs against a reference implementation for a set of curated fixtures in `atlas_test_data`.
  - Some tests are developer-only and auto-skip when large local datasets are not available.

Native Atlas HDF5 images

- Use the library defaults to discover chunk addresses. Configure the pixel cache on a fresh
  file access property list. Copying the default list shares its underlying HDF5 handle.
- Paged and full-image reads share the [direct chunk decoder](../src/img/zimghdf5.cpp). Each DEFLATE
  chunk must contain one complete zlib stream that expands to the full padded chunk size. Propagate
  corrupt-stream errors to the caller. Retrying through HDF5 can silently accept malformed data.

Native TIFF And OME-TIFF

- Plain TIFF and OME-TIFF share the native `ZTiff` parser/decoder. `ZImgTiff::readInfo` detects tiled normal TIFF IFDs and creates `ZImgTileSubBlock`s that match the file's tile size; stripped TIFFs use 512x512 logical subblocks. `ZImgTiff::readImg` uses `ZTiff::readRegionFromIFD` so region requests decode only intersecting tiles or, when the file's `RowsPerStrip` permits it, only intersecting strips. One-strip-per-plane TIFFs still require libtiff to decode that strip, but Atlas no longer allocates and copies a full output plane for small region reads.
- Native plain TIFF export writes 512x512 tiled pages by default. This keeps large Atlas-generated TIFFs pageable for interactive rendering while preserving classic TIFF/BigTIFF selection based on projected payload size.
- The native reader treats OME XML `TiffData` as authoritative for scene, Z, C, and T mapping. Do not assume physical IFD order is `ZCT`; multi-series and non-linear IFD layouts must map through the parsed plane table.
- Some legacy writers emit explicit `TiffData IFD` values as 1-based indexes. Atlas only applies that compatibility normalization when the zero-based interpretation reaches past the last IFD; valid zero-based mappings that intentionally start at IFD 1 are left unchanged.
- OME SubIFDs are pyramid sub-resolutions. Reduced-resolution SubIFDs are exposed as `ZImgSubBlock`s when their dimensions form integer XY downsample ratios relative to resolution 0. Resolution 0 remains the canonical scene geometry used by `ZImgInfo`.
- Native region reads use `ZTiff::readRegionFromIFD` so tiled and stripped TIFF pages can serve just the requested XY/C window. Keep this path free of Java/Bio-Formats dependencies.
- Binary-only OME-TIFFs may point at a companion OME metadata file via `BinaryOnly MetadataFile`; Atlas resolves the companion metadata relative to the binary TIFF and still reads pixels natively from the referenced TIFF files.
- Writer output uses OME 2016-06 XML with explicit one-plane `TiffData` entries matching the full-resolution IFD order written by Atlas. `ZImgOmeTiff::writeImg` writes 512x512 tiled TIFF pages and automatically attaches XY-only SubIFD pyramid levels while keeping reduced images out of OME `TiffData`, as required by the OME SubIFD pyramid contract.
- BigTIFF output is selected automatically for `.ome.tf2/.ome.tf8/.ome.btf` filenames or when the projected full-resolution plus pyramid payload is too large for classic TIFF offsets.
- Targeted regression coverage lives in `test/zimgtifftest.cpp`, `test/zimgometifftest.cpp`, and `test/zimgometiffpacktest.cpp`; fixtures are generated at runtime for native TIFF tiled/stripped paging, multi-series `TiffData` mapping, multi-file and binary-only metadata resolution, SubIFD pyramid reads, tiled pyramidal writes, and pack overview selection.

### Vaa3D images and projects

[`ZImgV3DPbd`](../src/img/zimgv3dpbd.cpp) serves the viewer, tracing commands and Python.
Header queries are cheap. The first pixel or tile request validates the complete packet stream
and builds a sparse index. Each restart needs the preceding value because differences can
span rows, planes and channels. Workers share checkpoints and keep independent read buffers.
Keep [Vaa3D project import](USER_GUIDE.md#42-images) explicit because Bio-Formats also uses
`.ano`. Resolve links relative to the project and preserve SWC coordinates in source voxels.
See the [Vaa3D import checks](TRACING_STUDIES.md#1-image-and-project-import-verified) and [tracing roadmap](TRACING_ROADMAP.md).

### Native CZI mosaics

- At acquisition resolution the highest valid mosaic index (M) wins within each plane and channel.
  Z selects the focal plane. Atlas preserves directory order for ties, missing indices and reduced
  pyramid levels. See the [ZEISS scaling accessor](https://github.com/ZEISS/libczi/blob/main/Src/libCZI/SingleChannelScalingTileAccessor.cpp#L181-L240).
- Missing channels and invalid pixels leave earlier measurements visible. For restitching, a
  full-resolution crop matching a unique, complete, unmasked acquisition can extract that tile.
  `test/zimgczioverlaptest.cpp` exercises direct, paged and tracing reads.

### Bio-Formats Image Bridge

- Atlas reads Bio-Formats-backed image files through `ZImgBioFormats`.
  - Protocol definition: `src/protos/bioformats_bridge.proto`.
  - C++ client: `src/img/zbioformatsbridgeclient.*`.
  - Atlas reader: `src/img/zimgbioformats.*`.
  - Java bridge source: `src/bioformats_bridge/src/main/java/org/fenglab/atlas/bioformats/AtlasBioFormatsBridge.java`.
- Runtime requirements:
  - `bioformats_package.jar`
  - `atlas-bioformats-bridge.jar`
  - Java 11 or newer runtime.
- For local tests, [ztest.h](../test/ztest.h) looks for both JARs in `src/3rdparty/build/jars/`.
  It uses the Java runtime in `src/3rdparty/build/jre` on x86_64 or `jre-arm` on arm64.
  On macOS the runtime home is `Contents/Home` inside that directory.
- On macOS the TurboJPEG JNI wrapper needs JDK headers. If the dependency build cannot find them,
  check `JAVA_HOME` or the JDK selected by `/usr/libexec/java_home`.
- Automatic reads try native readers in priority order and stop at the first successful read.
  Probing the `ZImgBioFormats` fallback can launch Java. Keep its content probe available for
  extensionless or uncommon files and when a native reader cannot decode the file.
- Subblocks created by the Bio-Formats reader use `FileFormat::BioFormats` explicitly. This avoids repeatedly rediscovering the reader during tiled 2D/3D paging and prevents native extension matches from stealing Bio-Formats-managed tile reads.
- Bio-Formats sub-resolutions are exposed in the bridge metadata. Atlas keeps resolution 0 as the canonical image geometry and adds compatible integer-ratio Bio-Formats pyramid levels directly to the `ZImgPack` tile index, so large pyramidal files can serve overview tiles from Bio-Formats instead of forcing Atlas to synthesize every pyramid level from full-resolution reads.
- Bio-Formats thumbnails are read through a dedicated streamed bridge command. Thumbnail support is best-effort because not every Bio-Formats reader provides useful thumbnail planes.
- Atlas sends dataset metadata, region, and thumbnail requests through the bridge. Java bridge implementation details and optimization policy live under `src/bioformats_bridge/`.
- C++ treats bridge transport/process failures as recoverable. When the bridge exits or the selected transport becomes unusable, Atlas starts a fresh Java bridge on demand and retries the failed request once. Bridge response status errors propagate to the caller.
- Dataset info reads still open synchronously before returning. This preserves Atlas' existing local-file behavior, where callers receive complete structural information instead of progressive/async placeholders.
- Desktop Atlas schedules a background Bio-Formats warmup after the main window is shown. Warmup starts the selected Java bridge, performs the runtime handshake, and caches the supported reader list without blocking first paint.

Neuroglancer Precomputed (HTTP)

- Atlas can load Neuroglancer “precomputed” volumes over HTTP (both unsharded and sharded storage via `"sharding": {"@type":"neuroglancer_uint64_sharded_v1", ...}`) with these chunk encodings:
  - `encoding: "raw"` — little-endian raw voxel bytes (Fortran order).
  - `encoding: "jpeg"` — requires `data_type: "uint8"` and `num_channels` ∈ {1, 3}.
  - `encoding: "png"` — requires an unsigned `data_type` with 1 or 2 bytes/voxel and `num_channels` ∈ {1, 2, 3, 4}. Output is decoded to planar channel order.
  - `encoding: "compresso"` — requires an unsigned `data_type` with 1/2/4/8 bytes/voxel and `num_channels = 1` (segmentation-style labels).
  - `encoding: "compressed_segmentation"` — requires `data_type` ∈ {`"uint32"`, `"uint64"`} and `compressed_segmentation_block_size`.
  - Sharded volumes require HTTP `Range` support; Atlas supports `minishard_index_encoding` and `data_encoding` of `raw` or `gzip` as specified in Neuroglancer’s sharded format. (Sharding `data_encoding` is applied first, then the per-scale chunk `encoding` is decoded.)
  - Networking is routed through `src/atlas/zhttpclient.h` and `src/atlas/zhttpclient.cpp`, with the runtime backend selected by `--atlas_http_backend=proxygen|curl`.
    - `proxygen`: `src/atlas/zproxygenhttpclient.h` and `src/atlas/zproxygenhttpclient.cpp`.
      - For non-`Range` requests, Atlas advertises `Accept-Encoding: br, gzip, zstd` and transparently decodes `Content-Encoding` (`br`/`gzip`/`deflate`/`zstd`) before returning bytes to callers.
      - For `Range` requests, Atlas forces `Accept-Encoding: identity` and rejects encoded responses to preserve byte-exact range semantics (required by sharded Neuroglancer formats).
      - For direct connections (no proxy), Atlas resolves hostnames via the OS system resolver and passes the resolved IP to Proxygen (bypassing Proxygen’s c-ares coroutine DNS path). This is a stability workaround for reproducible SIGSEGV crashes observed under heavy timeout churn with some unstable servers.
      - The external Fizz/Proxygen build is patched in `util/build_ext_libs.py` in several Windows-motivated lifetime-hardening spots derived from dump analysis: direct `HTTPCoroConnector` coroutines actively cancel in-flight connect callbacks before unwinding on coroutine cancellation; `AsyncFizzClient` routes its public close paths through an explicit in-flight-connect cancellation helper so the connect keepalive is released coherently during teardown; and `HTTPConnectStream` always retains a keepalive on the underlying proxy session while using an explicit ownership flag to decide whether destruction should drain that session.
    - `curl`: `src/atlas/zcurlhttpclient.h` and `src/atlas/zcurlhttpclient.cpp`.
      - Matches the same higher-level Neuroglancer semantics as the Proxygen path: non-`Range` requests allow transparent content decoding, `Range` requests force identity encoding, and anonymous/public missing remote objects still normalize `403`/`404` to soft-miss. Credentialed private object-store requests preserve `403` as an access/auth error and treat only `404` as a missing object.
      - Uses the same OS proxy strategy flag (`--atlas_http_proxy_strategy`) and the same HTTP disk cache (`src/atlas/zhttpdiskcache.*`), so backend switches do not require format-layer changes.
      - Trust-source selection is shared in `src/atlas/zhttptruststore.*`, but the non-Windows defaults are backend-aware: on Windows both backends share `--atlas_http_windows_trust_source=auto|windows_store|bundled_pem`; on macOS the curl backend prefers the native/default trust path, while Proxygen continues to use PEM discovery.
      - OS proxy lookup/parsing is shared in `src/atlas/zhttpsystemproxy.*`, but proxy support remains backend-specific: Proxygen supports only plain HTTP proxies without credentials, while curl additionally accepts SOCKS5 proxies and proxy credentials returned by the OS settings.
      - Retry policy is shared in `src/atlas/zhttpretrypolicy.*`: transport exceptions use shared unstable-network heuristics, anonymous/public `403/404` missing-object responses remain soft misses, credentialed private `403` responses remain access/auth errors, and transient response statuses (`408`, `421`, `425`, `429`, `500`, `502`, `503`, `504`) re-enter the retry/backoff loop instead of being cached as completed responses.
      - When debugging curl behavior, check which library Atlas links. Windows uses the SDK in
        `src/3rdparty/build`, macOS uses the system libcurl and Linux links the static libcurl built by
        `util/build_ext_libs.py`. The Linux build supports HTTP/1.1, HTTP/2, HTTP/3, HTTPS proxies,
        Brotli, zstd, cookies, HSTS and Alt-Svc.
      - Curl runtime policy is intentionally protocol-neutral: Atlas sets `CURL_HTTP_VERSION_NONE` and logs the negotiated protocol at verbose logging levels. HTTP/3 is a compiled capability on Linux, not a default requirement; forcing HTTP/3 or persistent Alt-Svc cache state should be handled as a separate runtime policy change.
  - Optional persistent HTTP disk cache (SQLite-backed, cross-OS) is implemented in `src/atlas/zhttpdiskcache.h`, `src/atlas/zhttpdiskcache.cpp`, and `src/atlas/zsqlitelrucache.h` / `src/atlas/zsqlitelrucache.cpp` and is integrated into both HTTP backends before/after network fetches (cache lookup before network; store only after non-missing, non-retryable completed responses).
    - Enable with `--atlas_disk_cache_http_max_bytes=<N>` (default 20 GiB; set to 0 to disable).
    - Async write queue: `--atlas_disk_cache_http_async_max_pending_bytes=<N>` bounds queued SQLite writes (touch/put/erase). Values smaller than 256 MiB are clamped to 256 MiB. When the queue is full, disk writes are dropped (best-effort cache semantics).
    - Read path: synchronous point lookups using per-thread read-only SQLite connections (so concurrent readers do not block each other); LRU touches happen asynchronously.
    - Shared SQLite tuning flags for all Atlas disk-cache buckets:
      - `--atlas_disk_cache_sqlite_reader_cache_bytes=<N>` and `--atlas_disk_cache_sqlite_writer_cache_bytes=<N>` tune SQLite's per-connection pager-cache budgets.
      - `--atlas_disk_cache_sqlite_mmap_bytes=<N>` tunes the SQLite memory-mapped I/O window (`0` disables mmap).
      - `--atlas_disk_cache_sqlite_touch_min_interval_seconds=<N>` coarsens persistent touch-on-read LRU updates to reduce background write churn from read-heavy workloads.
      - `--atlas_disk_cache_sqlite_journal_size_limit_bytes=<N>` sets SQLite's WAL journal size limit (`-1` leaves SQLite's default).
      - `--atlas_disk_cache_sqlite_page_size=<N>` applies a larger SQLite page size to newly created cache DBs only; delete/recreate existing cache DBs to adopt a new page size.
    - Optional location override: `--atlas_disk_cache_dir=<path>` (otherwise uses the Atlas cache/config directories).
    - The cache is keyed by `(credential/cache partition + URL + Range)` and stores the already-decoded bytes returned to callers (after HTTP-level `Content-Encoding` handling). The partition is empty for anonymous/public reads and provider-scoped for signed private object-store reads so shared URLs do not cross-pollute cached bytes across identities.
    - Multi-process RW: multiple Atlas processes may concurrently read/write the same cache DB. SQLite contention yields best-effort behavior (writes may be dropped; reads degrade to cache misses).
    - On disk, the cache lives at `<root>/atlas_disk_cache_v1/http.sqlite` (WAL mode).
  - Additional persistent cache buckets can live under the same `<root>/atlas_disk_cache_v1/` directory (each bucket is its own SQLite DB).
    - The writer groups consecutive pending access-time updates without waiting for more hits.
      Each hit keeps its timestamp and queue reservation. Never group across a write, erase
      or drain, or let a delayed hit move a newer timestamp backwards.
    - When stored data must be regenerated, increment `kCacheGeneration` in `ZSqliteLRUCache`.
      The first writer resets each older cache through SQLite and publishes the new layout atomically.
      Keep the SQLite schema version stable while older builds can still use the tables.
      Never unlink a live database or its WAL.
  - `ZImgCache` keys decoded tiles by shared `ZImgSubBlock` identity. Aliases share a pack.
    Atlas removes its entries on save, failed open or final close. Readers retain their pixels,
    and fingerprinted regions remain reusable across opens.
  - Joined scenes and files share one sampling grid per output image. Whole images and crops
    must agree on sample positions. Use a finer level across the join when any contributor
    lacks the overview or a CZI overview omits an acquired plane.
  - Concurrent local paging requests for the same tile share a decode. Waiters suspend so the
    worker can read other tiles. Publish the pixels or error before checking the reader's own
    cancellation. Each request checks cancellation before copying into its destination. Keep
    synchronous readers independent because they may hold file locks or need the same worker pool.
  - Local region, preview and tracing reads follow the reader's tile order. Parallel copies must
    write disjoint pixels. Native planar mosaics copy only visible spans where tiles overlap.
    Pyramid queries must include the decoded edges. Cache only complete regions, even when a
    late cancellation prevents delivery to the caller.
  - Paged image sequences can occupy every worker of Folly's global CPU executor with tile reads.
    When a worker reads sequence metadata synchronously, `ZImgIO::readInfos` collects the file
    headers inline. Queuing them back to that pool would leave every worker waiting for another
    worker. Callers outside the pool can still read headers in parallel.
  - After a batch of file-backed 3D reads, [ZPagingMemory](../src/atlas/zpagingmemory.h) uses
    process and system memory signals to trim cold decoded tiles. Shared GPU data may already
    count toward the process footprint. Keep physical RAM separate from worker budgets and
    [user cache limits](USER_GUIDE.md#image-cache-memory).
  - For local files, `ZImgRegionCache` shares its [memory budget](USER_GUIDE.md#image-cache-memory)
    between converted bricks and raw previews. Bricks depend on display range. A preview keeps
    all channels in source units for a given size and time point. Disk-backed previews use the
    dataset fingerprint across reopens. When the original is already in RAM, share only
    downsampled previews of that loaded snapshot, in memory. Replacing the file must not
    change an open image. Size the LRU segments from the region budget and CPU concurrency.
    Skip previews larger than one segment so they cannot evict bricks and then evict themselves.
  - Histogram and upload work can outlive both the image pack and the volume. In `Z3DImg`,
    borrow native-size RAM pixels only during conversion and publish independently owned
    channels. A view of a cached preview must retain its immutable owner. Share the preview
    only when every channel can use it, since any one view retains the entire image.
  - Keep display bounds in source units, including fractional endpoints on integer images.
    Use the same clipping rule for resident channels, previews and paged bricks. A cached
    block maximum must never round down across the display minimum. When conversion changes
    the stored bytes, version the converted-region key independently of raw previews.
  - Whole-channel display conversion can split scaling across disjoint voxel ranges.
    Finish every write before returning the image and check cancellation before publishing
    replacements. Keep individual brick conversions serial because paging already processes
    multiple bricks concurrently.
  - When resizing only X and Y, `ZImg::resized` passes the contiguous planes of each time
    point to Highway together. They share filter weights and finish one plane at a time
    so the temporary memory budget still covers just one plane. Time points can have
    separate allocations.
  - The persistent caches store compressed regions in `imgregion.sqlite` and raw previews in
    `imgpreview.sqlite`. Only `ZImgPreviewDiskCache` persists previews. Neuroglancer regions
    remain memory-only. Reads are synchronous and writes are best effort on a bounded queue.
  - Reserve space for an image region before starting compression. Encoders run independently
    of paging. The SQLite writer consumes results in queue order so an older brick cannot
    overwrite a later replacement or undo an erase. Only the writer waits for compression.
    If the database closes permanently, stop admitting work and release the writer at shutdown.
- Dataset parsing + chunk addressing lives in `src/atlas/zneuroglancerprecomputed.h` and `src/atlas/zneuroglancerprecomputed.cpp` (reads `.../info`, then fetches chunks on demand).
  - Shared dataset/root URL normalization for Neuroglancer sources lives in `src/atlas/zneuroglancerurl.h` and `src/atlas/zneuroglancerurl.cpp`.
  - The lowest-level transport seam for remote reads lives in `src/atlas/zremoteobjectstore.h` and `src/atlas/zremoteobjectstore.cpp`. `ZHttpRemoteObjectStore` is the default implementation and adapts the runtime-selected HTTP backend behind `ZHttpClient`. Top-level entry points can still accept an injected store for tests or alternate remote backends, but reader internals should not thread raw stores around.
  - Provider-aware cloud-object handling lives in `src/atlas/zcloudobjectstore.h` and `src/atlas/zcloudobjectstore.cpp`. Neuroglancer open/state entry points wrap the default HTTP store for `gs://`, `s3://`, and recognized GCS/S3 HTTPS roots so object-store identity remains available after URL normalization to HTTPS.
    - Public/anonymous buckets remain plain HTTPS reads. `--atlas_s3_auth=auto` signs S3 requests when the AWS credential chain provides credentials; `required` fails at request decoration time when credentials are unavailable; `anonymous` leaves S3 requests unsigned. Profile selection follows `--atlas_s3_profile`, then `AWS_PROFILE`, then `default`. Static credentials come from standard AWS environment variables first, then the selected AWS profile in the shared credentials/config files. Region and endpoint configuration use standard AWS environment variables first, then profile/config values, including service-specific S3 endpoint URL and `s3.addressing_style`. `AWS_CONFIG_FILE` and `AWS_SHARED_CREDENTIALS_FILE` select the AWS config/credentials file locations. GCS private reads use a bearer token from `--atlas_gcs_bearer_token_file`; `--atlas_gcs_auth=auto` uses the token file when configured and reads anonymously when no token file is configured, `required` requires a readable token file, and `anonymous` leaves GCS requests unsigned.
    - Credentialed reads set `ZHttpGetRequest::cachePartition` and `ZHttpGetRequest::missingResourcePolicy` before hitting the HTTP backend. This keeps the persistent HTTP cache separated by provider credential scope and avoids converting private `403 AccessDenied` responses into missing-resource soft misses.
  - The reader-facing remote I/O boundary lives in `src/atlas/zneuroglancerremotecontext.h` and `src/atlas/zneuroglancerremotecontext.cpp`. A `ZNeuroglancerRemoteContext` owns the remote object store plus the request timeout for one reader/source instance, so internal Neuroglancer helpers and child readers share one context object rather than rebuilding transport state at every layer.
  - Shared remote object/range reads on top of `ZRemoteObjectStore` live in `src/atlas/zremoteobjectreader.h` and `src/atlas/zremoteobjectreader.cpp`. This is the low-level implementation layer used by `ZNeuroglancerRemoteContext`; it keeps HTTP status/range validation, stats accounting, and soft-miss semantics out of the individual readers.
    - Exact byte-range requests are carried through that stack as typed request metadata (`ZHttpGetRequest::exactByteRange`), and the HTTP backends plus HTTP disk cache synthesize/validate the `Range` header from that metadata instead of inferring range semantics back from raw header text.
  - Shared sharded Neuroglancer storage helpers live in `src/atlas/zneuroglancershardedreader.h` and `src/atlas/zneuroglancershardedreader.cpp`. They operate on `ZNeuroglancerRemoteContext`, keeping shard/index/minishard probing and gzip/raw sharded decode logic consistent across volume, mesh, skeleton, and annotations readers.
  - Chunk decode helpers live in `src/atlas/zneuroglancerprecomputedchunkdecoder.h` and `src/atlas/zneuroglancerprecomputedchunkdecoder.cpp`.
  - Sharded-format helpers are in `src/atlas/zneuroglanceruint64sharding.h` and `src/atlas/zneuroglanceruint64sharding.cpp`.
- Neuroglancer “viewer state” import (Option A):
  - Parser: `src/atlas/zneuroglancerstate.h` and `src/atlas/zneuroglancerstate.cpp` extracts supported precomputed volume layers (image + segmentation), segmentation `segments` visibility (`!id` means hidden), the top-level `selectedLayer.layer`, and records warnings for skipped/unsupported layer types. Supported volume-source forms currently include direct `precomputed://...` roots and datasource URLs ending in `|neuroglancer-precomputed:`.
  - UI entry point: `ZImgDoc::loadNeuroglancerState()` opens those layers and can also apply per-dataset source overrides (mesh/skeleton/annotations) discovered from the state (configuration only; unsupported layers are not created as objects in Atlas yet).
  - The same state-input decoder is also used by the 2D clipboard mesh loader: if the clipboard contains a Neuroglancer share link / JSON for the active segmentation dataset, Atlas synchronizes already-loaded mesh object visibility to the parsed `segments` state before loading any missing visible meshes. Plain clipboard ID lists still work as a fallback.
- Caches (per opened Neuroglancer volume):
  - `--atlas_ng_precomputed_chunk_cache_memory_proportion` and
    `--atlas_ng_precomputed_minishard_index_cache_memory_proportion` each take a fraction of RAM
    in `[0, 1]`.
  - Integration point is `ZImgPack`: 2D uses on-demand chunk reads for the visible viewport; 3D paging uses `ZImgPack::readRegionToImgAsync()` to populate the GPU page cache. Synchronous “hot-path” queries (`displayValue()`/`value()`) are cache-only to avoid blocking UI/render threads on network I/O.
  - 2D Neuroglancer rendering is progressive: cache-only (best-effort from cached chunks) → preview (fetch coarsest XY to fill holes) → final (fetch best-for-scale after debounce). Preview is skipped if coarsest XY coverage is already cached.
  - Preview/final 2D rendering now always uses the coroutine fan-out path on all platforms: Atlas computes the chunk set for the current epoch, launches detached `readChunkAsync(...)` tile workers, and posts each completed tile back to the UI thread progressively.
  - The cache-only 2D pass is also coroutine-backed now: Atlas captures the viewport/channel state on the UI thread and assembles one cached whole-pass result off-thread.
  - Synchronous Neuroglancer pack helpers continue to use bounded async chunk windows (`collectAllWindowed(...)`) rather than per-chunk blocking fan-out.
  - Keep `ZNeuroglancerPrecomputedVolume::readChunkAsync(...)` ownership-safe: it is a suspending API and must own its `Chunk` metadata by value rather than borrowing caller-owned chunk state across suspension.
- Neuroglancer segmentation extras:
  - Segment properties (`segment_properties/`) are supported via `ZNeuroglancerPrecomputedSegmentProperties` (`src/atlas/zneuroglancerprecomputedsegmentproperties.*`) and are loaded on demand by mesh/tooling paths (no explicit per-object button required).
  - Precomputed meshes (`mesh/`) are supported via `ZNeuroglancerPrecomputedMeshSource` (`src/atlas/zneuroglancerprecomputedmesh.*`).
    - `neuroglancer_multilod_draco` manifests are parsed completely, including clip bounds, per-row offsets, LOD scales, and the octree needed for view-guided chunk selection.
    - Global mesh-source reuse is split deliberately: open-time metadata (normalized source URL, mesh type, parsed multi-LOD info, base geometry transform) is shared only within the same remote-store content scope, while each live `ZNeuroglancerPrecomputedMeshSource` still owns its own `ZNeuroglancerRemoteContext` plus manifest/chunk caches. This avoids cross-store/session aliasing while still reusing dataset metadata work where the store contract says the bytes are equivalent.
    - 2D right-click mesh import still creates a normal `ZMesh` object in `ZMeshDoc`, but Atlas now stores the imported coarse geometry plus normalized Neuroglancer external-source metadata (`src/atlas/zneuroglancerexternalsource.*`) instead of immediately replacing the mesh with a whole-object finest decode.
    - `ZMeshDoc` also keeps a runtime-only `ZNeuroglancerRemoteContext` sidecar for external-source meshes. It is not serialized into the scene file, but `Z3DMeshView` passes it to `Z3DMeshFilter` so same-session runtime LOD reopen reuses the live volume's remote backend/session when one is available.
    - When a Neuroglancer external-source mesh is attached and its transform scale is still default (or the previous mesh auto aspect scale), `Z3DMeshFilter` initializes `coordTransform.scale` from the persisted `base_resolution_nm` as `(1, 1, voxelSizeZ / max(voxelSizeX, voxelSizeY))`. This matches the 3D image view's voxel-aspect display scale for anisotropic datasets. Scene `View3D` transforms remain authoritative: saved per-object scene parameters applied after filter creation can override this auto-initialized default.
    - Runtime LOD now lives in `Z3DMeshFilter`: the 3D filter opens the multiscale mesh source on demand, streams the full coarsest "base row" working set asynchronously in small batches while continuing to render the imported coarse mesh, and only then swaps the rendered mesh list to runtime chunk partitions and progressively refines visible rows. Document geometry is never mutated during interaction. Source-open and per-row chunk loads run on the Atlas background executor, completion is posted back to the filter thread with queued Qt calls, filter-wide plus per-row cancellation propagate down to source-level safe points before parse/decode/cache publication, and the long per-row decode/build loops now poll cancellation internally so obsolete refinement rows can stop within CPU-heavy Draco decode / mesh-build work instead of only between major awaits. Once base coverage is ready, view-driven refinement pauses while the camera is actively moving and resumes after the idle debounce; Atlas renders from already loaded chunks during interaction instead of enqueueing new refinement rows.
    - Runtime LOD frustum and screen-space detail selection evaluate manifest chunk bounds in Neuroglancer's stored multi-LOD coordinate system, then compose the mesh source's stored-to-local-voxel transform before the filter `coordTransform`. This is required for datasets whose mesh transform differs from the segmentation base resolution (for example stored X/Y coordinates that are 2x larger than local voxels).
    - Runtime LOD selection uses the stable engine output size (propagated to filters via `updateSize()`) as its screen-space input. It must not depend on the filter's transient per-pass viewport, because compositor passes temporarily override that state (and the Vulkan path restores it after recording), which can otherwise stall async refinement until another camera move re-dirties the filter.
    - The runtime LOD scheduler keeps the current desired row frontier separate from async dispatch. Selection updates the stored frontier, and row completion only frees capacity plus re-pumps that frontier; cancellation never chooses retry rows on its own. This prevents backend switches or rapid view changes from leaving desired rows stranded in a "not loaded, not in flight" gap once cancelled work drains.
    - Interaction is intentionally biased toward responsiveness: while the camera is moving, Atlas uses a looser detail cutoff; after a short idle debounce it requests finer visible chunks. Non-multiscale mesh sources stay on the static import path.
    - A deferred mesh has no usable cut limits until its manifest arrives. Preserve local cuts during
      loading, then constrain the latest values to the mesh bounds. Untouched endpoints follow the bounds.
    - Resolve all visible mesh manifests before selecting export detail or sharing the camera with tile workers.
      Each engine shares one loading window across visible meshes. Group small selections within the idle
      row and byte budgets. A larger selection keeps its own rolling row window. Workers load immutable
      fragments and the render thread applies each result to its source mesh. Keep successful rows for
      retry, but abort the frame and release its selection if any required row is missing.
      Keep the manifest and its fragment offsets alive together throughout row loading.
    - Select mesh detail for the full frame. A tile may omit draws for fragments entirely outside
      its guarded area. Preserve the original fragment order and indices for uploads, transforms and picking.
    - An unchanged ordered list of immutable submeshes can reuse geometry within the same source lifetime. Refresh
      transforms and material values independently. Imported meshes can change in place, even at the same vertex count.
    - Saving/exporting an external-source Neuroglancer mesh materializes the finest mesh into the document before writing, clears the external-source JSON, and emits `meshChanged` so 3D views drop runtime LOD and treat the mesh as an ordinary local object.
  - Precomputed skeletons (`skeletons/`) are supported via `ZNeuroglancerPrecomputedSkeletonSource` (`src/atlas/zneuroglancerprecomputedskeleton.*`) and are imported into `ZSkeletonDoc` for SWC-like rendering.
  - Precomputed annotations collections are supported via `ZNeuroglancerPrecomputedAnnotationsSource` (`src/atlas/zneuroglancerprecomputedannotations.*`):
    - Relationship index loads (segment/object id → annotations) are used for “Load Neuroglancer Annotations for Segment …” actions.
    - Spatial index loads (voxel AABB → annotations) are used for “Load Neuroglancer Annotations in View (spatial index)…”.
    - POINT/ELLIPSOID annotations are imported as `ZPuncta` and rendered in 3D via `Z3DPunctaFilter`; ellipsoids preserve anisotropic radii (see `src/img/zpunctum.*` and `src/atlas/z3dpunctafilter.*`).
    - LINE/POLYLINE annotations are imported as `ZSkeleton`.
  - Mesh/skeleton source resolution:
    - If the segmentation `info` declares `mesh`/`skeletons` keys, Atlas uses those directory URLs.
    - Otherwise, users can configure per-dataset overrides on the `ZImgPack` (UI: Object View Setting → “Neuroglancer Sources”). These overrides are serialized in `.scene` files and used by the right-click import actions (Atlas does not prompt for source URLs in the context menu).
    - For meshes, Atlas also persists the resolved mesh source URL plus the segmentation base resolution/voxel offset in the external-source JSON so restored scenes can reactivate runtime 3D LOD without reopening the original segmentation picker workflow.

Testing (Linking Atlas Code)

- Atlas is still a Qt GUI app. Most toolchains build the non-entry-point application code as one static `atlas_lib`.
  Classic MSVC uses a split-library workaround internally to keep Windows COFF archives under the 4GB LTCG limit, but
  tests should still consume the `atlas_lib` umbrella unless a narrower target is intentionally exposed for that
  platform-specific split.
- Atlas test binaries use the custom `atlas_test_main` target from `test/test.cmake`. The shared main
  parses Atlas/Abseil flags and installs the `ZImgInit` test environment, which keeps Bio-Formats/JRE-backed tests and
  image-runtime shutdown behavior consistent with the application.
- Test data and third-party runtime paths are provided through the shared `atlas_test_paths` target. Use the helpers in
  `test/test.cmake` rather than adding `ztestmain.cpp` or those compile definitions directly to a new executable:
  - `atlas_test_main` publishes `atlas_test_paths`, `GTest::gtest`, and `img`.
  - `add_gtest_executable(name)` links `atlas_test_main`.
  - `add_atlas_gtest_executable(name)` links `atlas_test_main` plus `atlas_lib` (full Atlas umbrella).
  - An intentionally opt-in executable that must not be registered with CTest may link `atlas_test_main` and `atlas_lib`
    directly.
  - Custom-main tools that include `test/ztest.h`, such as `zbenchmark`, should link `atlas_test_paths` directly.
- Runtime resources (shaders/assets) remain app-packaged; unit tests around Vulkan/RAII pipeline contracts do not depend on runtime discovery.
- Run `ctest --test-dir build/Release -R ZVulkanShaderLayoutTest --output-on-failure` after changing a Vulkan
  uniform block or push constant. This test uses `glslc` and the `spirv-cross` executable from the Vulkan SDK
  and runs without a GPU or Vulkan driver. Set `ATLAS_SPIRV_CROSS` in CMake if the executable is elsewhere.
  - The test reads the shader list from the application build. It reflects the optimized SPIR-V files and
    compiles temporary copies with names retained to detect swaps between members of the same type.
  - Keep the upload types in `zvulkanuniforms.h` and `zvulkanpushconstants.h`. Register new blocks and any
    field aliases in `test/zvulkanshaderlayouttest.cpp`. Use the host member types, sizes and offsets.
    Explicitly describe any shorter prefix consumed by a shader. The test rejects unknown reflected blocks.
  - The test compares descriptor sets and bindings, member types and offsets, matrix order and stride,
    array lengths and strides, and nested structures. GPU tests still need to check the values supplied
    at draw time and the resulting pixels.
- GPU/UI-heavy tests should be gated/opt-in and prefer offscreen surfaces or SwiftShader where available.
- `zvulkandevicesupporttest` keeps pure device-selection coverage in normal Release `ctest` discovery. Its Vulkan startup,
  lifetime, and wrong-thread tests are correctness-only and skip unless `ATLAS_ENABLE_VULKAN_SMOKE_TEST=1`; when enabled,
  ensure a Vulkan ICD is available. Use `VK_DRIVER_FILES`/`VK_ICD_FILENAMES` when selecting an explicit hardware-backed
  or CPU software ICD. The tests verify context, logical-device, VMA startup, and device-owned bindless slot/retirement
  lifetimes. Keep this local smoke test focused on correctness. Do not add performance assertions.
- `zvulkantileworkerpooltest` covers block-ID compaction, linear-script cancellation and tile workers on the canonical
  adapter or two distinct devices. Vulkan cases check for `ATLAS_ENABLE_VULKAN_SMOKE_TEST=1` before constructing
  `QApplication`, a rendering engine or a `ZVulkanContext`. `CancelledPreFrameFlushDiscardsPendingWorkWithoutWarning` verifies that expected pre-frame
  cancellation releases deferred CPU work without opening a Vulkan frame or emitting the unexpected-abandonment warning.
  The same executable embeds the OpenGL shaders for the shared camera-return test. Run
  `ATLAS_ENABLE_OPENGL_SMOKE_TEST=1 build/Release/zvulkantileworkerpooltest --gtest_filter='Z3DImagePagingTest.*'`
  on a GL-capable Qt platform. The OpenGL and Vulkan cases use the same gray MIP and opaque green slice.
  Both must be visible so a change of layer is detectable even at equal grayscale intensity. The test checks
  the allocated grid and the two uploads on return to A with eight slots. It also compares A after reversing
  discovery order with a 5 × 3 × 1 grid. Compare images within each grid and device.
  For depth, fog and tiled geometry, enable both smoke variables and run
  `build/Release/zvulkantileworkerpooltest --gtest_filter='*ImageDepthTest.*:Z3DGeometryTest.*'`.
  The geometry cases compare tiled and untiled shading and check picking and depth. Include end-on
  cylinders, segments crossing the eye plane and objects spanning a whole tile when changing bounds.
  The `*AnalyticSilhouetteKeepsDiagonalEdge` cases roll an orthographic view by 45 degrees and
  check 24 equally inset edge pixels along with their inner and outer neighbors on each backend.
  The two-volume test reverses the viewing direction while preserving object order, then changes
  the weight scale. The fog test checks attenuation and the color gradient on a flat mesh, then
  compares the same rows across tile boundaries with and without supersampling.
  The executable is outside CTest and skips all cases when both variables
  are unset. The distinct-device case also skips unless the canonical engine exposes
  at least two planning-compatible physical-device UUIDs. The runtime gate does not remove Atlas's Vulkan SDK and
  shader-compiler build prerequisites.
- `z3drenderglobalstatetest` is CPU-only. It verifies independent thread-local frame-token sequences, render/performance
  context, cancellation checkpoints, and exclusive cancellation-source ownership without constructing a Vulkan context or
  logical device.
- Neuroglancer precomputed E2E tests:
  - `test/zneuroglancerprecomputede2etest.cpp` is a networked smoke test (public GCS URLs) gated by `ATLAS_ENABLE_NETWORK_TESTS=1`.
  - The same test file exercises both HTTP backends. Atlas test binaries use the test main rather than the app main, so backend selection is set inside the test with Abseil flags instead of relying on application flagfile setup.
Agents: Preview Screenshots

- The Python agent tools expose a headless preview renderer for 3D animation verification.
- Tool: `animation_render_preview` (saves current animation to a temp file and renders exactly one PNG frame via the Atlas binary in offscreen mode).
- Privacy/consent: The CLI prompts once per session for consent to use preview screenshots for verification (default allow). This decision is stored in the session state; you can toggle at runtime via `:screenshots on` / `:screenshots off`.
- Binary resolution: The tool uses `--atlas-dir` if provided to the agent CLI, or searches default install locations.
- Typical usage:
  - `python -m atlas_agent --atlas-dir /Applications/fenglab/Atlas.app` then accept the startup consent prompt.

Agents: Camera Planning & Validation

- Essential tools (LLM function-calling):
  - `fit_candidates` → choose ids to frame (excludes Animation3D).
  - `camera_focus`, `camera_point_to`, `camera_rotate`, `camera_reset_view` → deterministic operators (UI parity) for stateless camera value generation.
  - `animation_camera_solve_and_apply` (modes FIT | ORBIT | DOLLY | STATIC) → solves and writes validated camera keys; clears existing keys in the time range by default. The tool sets the engine timeline time to `t0` before solving so adjacent segments start from the timeline pose (prevents boundary “camera resets”).
  - `animation_camera_validate` → dry‑run with constraints/policies; prefer strict first, then allow adjustments if needed.
  - Aspect ratio: camera planning/validation currently assumes a 16:9 “planning viewport” (matches common export defaults).
  - `animation_batch` → write non‑camera parameter keys atomically. Camera keys are written by `animation_camera_solve_and_apply` (do not wrap in batch).

- Deprecated/removed: all camera "recipe" tools. Compose motions with the general tools above; do not rely on hardcoded recipes.

Agents: Camera Planning & Validation (Example)

- Example (“rotate around the mesh 360° in 10 seconds”):
  1) Pick targets: `fit_candidates` or `scene_list_objects` → ids
  2) Solve + write: `animation_camera_solve_and_apply(mode='ORBIT', ids=ids, t0=0, t1=10, degrees=360, params={axis:'y'}, constraints={keep_visible:true, min_frame_coverage:0.0})`. This clears existing keys in [0,10] and writes validated keys.
  3) Set duration: `animation_set_duration(10)`.
  4) Optional validate: `animation_camera_validate(ids, times, values, constraints={keep_visible:true,min_frame_coverage:0.0}, policies={adjust_distance:false})` using the written keys.
  5) Preview (optional): `animation_render_preview(time=5)` for a mid‑orbit frame.
  - Note: `min_frame_coverage` is a **screen-space** framing metric (dominant-dimension bbox fill). Higher values push toward tighter framing (larger subjects). For close-ups, validate/solve against a smaller set of target ids and raise `min_frame_coverage` (and keep `margin` small).

Agents: Codegen Mode

- When tasks require loops, randomness, or file parsing (e.g., “for each SWC, randomly translate within ranges”, or “read transforms from file and apply”), prefer codegen over raw tool chaining.
- Workflow (multi‑step, iterative):
 - Discover with tools: `scene_list_objects`, `scene_list_params(id)`, `scene_bbox`.
 - Unified addressing across tools: use `id` only with reserved ids 0=camera, 1=background, 2=axis, 3=global, ≥4=object ids.
  - Generate a small plan‑only Python script using `atlas_agent.api` (SceneAPI/CameraAPI) to compute values (no writes). Run with `python_write_and_run` and print compact JSON.
  - Validate with tools: `scene_validate_params` or `camera_validate`; refine the script if invalid.
  - Generate an apply script to write keys/params; run; then verify (`scene_get_values(id)`, `animation_list_keys(id,json_key)`).
- Repair loop: On script errors (non‑zero exit), capture stdout/stderr, revise, and re‑run within guardrails (max attempts env `ATLAS_AGENT_CODEGEN_MAX_ATTEMPTS`, default 20; overall time budget). Stop early if errors repeat unchanged.
- Scripts should be focused, short, and use stdlib. Avoid monolithic “one‑shot” scripts.


Architecture Overview

- Main window (`ZMainWindow`) — 2D UI; hosts object manager, docks, menus.
- 3D window (`Z3DMainWindow`) — spawns a rendering thread and owns a `Z3DRenderingEngine` (moved to the rendering thread), and a `Z3DCanvas` on the UI thread.
- With [smooth navigation](USER_GUIDE.md#62-camera-navigation) on a direct canvas, refinement resumes on mouse release
  or a brief pause. A new move must request a fresh preview even when the compositor is already invalid.
  Keep the idle interval separate from the time allowed for a slow preview. Release can cancel a superseded
  preview immediately. Both that request and any delayed cancellation must target only the original preview.
  When a moving Vulkan view combines volumes and geometry and still needs refinement, let its GPU work
  finish before starting another preview. Use the same readiness check for new updates and completion
  callbacks. Restore normal queue capacity on release or pause. Keep it for single-pass views and for
  volumes without geometry.
  Publish each resize immediately for input and capture. Display the last completed image at native size
  until the next frame arrives. Finish pending Vulkan previews before replacing their targets and invalidate
  the old picking map until the compositor draws at the new size. Use Qt's nearest-pixel rounding for
  canvas dimensions. Keep pointer positions in logical coordinates until picking, and explicit export
  dimensions in physical pixels. Resolve **Use Window Size** on the rendering thread when animation
  export starts. Use the full canvas extent even when the current render target covers only one region.
- During direct input dispatch, listeners can reuse the last picking color at the same physical pixel.
  Resolve the color against the live object registry on each lookup. Discard it on a target change,
  nested dispatch or event exit. Depth and neighborhood queries remain independent.
- Rendering engine (`Z3DRenderingEngine`) — owns one complete GL or Vulkan rendering pipeline, including its context or
  device, scratch pool, global parameters, compositor, network evaluator, and per-object 3D views. Each active Vulkan
  pipeline uses one logical device; a Vulkan worker has immutable backend and exact-device-selection affinity.
- A canonical `Z3DRenderingEngine` may own an optional private `Z3DRenderingEngine::ZVulkanTileWorkerPool`. The pool is
  configured with compatible device selections; selecting the canonical device makes that engine one lane, while every
  noncanonical lane owns a `QThread`, its own render-thread executor, and a complete single-device Vulkan engine. Canvas
  setup prepends an omitted canonical selection to a nonempty list, so interactive Vulkan rendering assigns one persistent
  region to every effective participant. Generic and headless pool configuration remains exact. Fixed-size capture lets its
  lanes dynamically claim spatial tiles and assembles their valid pixels into one checked CPU frame.
- With no configured pool, rendering follows the ordinary canonical direct path. A single-tile capture, OpenGL rendering,
  and headless animation also use their existing direct or process-level paths; they do not publish worker state or route
  work across in-process devices.
- Parameter system (`ZParameter` + subclasses) — typed, QObject-based, with signals/slots and JSON (de)serialization.
  - Each parameter can now describe its own value JSON Schema via `ZParameter::valueSchema()`.
    - Default is permissive (any JSON). Subclasses override for precision (numeric scalars/vectors/spans, options, transforms, camera).
    - The Animation3D schema dumper queries `valueSchema()` and attaches `description()` when present.

Lookup Tables (LUTs)

- Colormaps (`ZColorMap`) and transfer functions (`Z3DTransferFunction`) are CPU-only. They expose:
  - `buildLUTBGRA8(width)` to generate an RGBA8 LUT in CPU memory.
  - `generation()` that increments on change for cache invalidation.
- Renderers/pipeline contexts create and cache backend LUT textures:
  - OpenGL: per-renderer 1D RGBA8 textures for colormaps/transfer functions.
- Vulkan: pipeline contexts create 2D Nx1 `ZVulkanTexture`s via a small helper so LUTs use one portable texture and sampling
  contract across Vulkan targets. LUTs are uploaded as RGBA8 and normally registered in the bindless sampled-image tables
  (set=0) for shader indices; explicitly documented push-descriptor pipelines bind their LUT texture directly instead.
  - Vulkan transient descriptor arena: pipeline contexts allocate truly transient *per-pass* descriptor sets from the
    backend's per-frame-slot arena via `Z3DRendererVulkanBackend::allocateFrameDescriptorSet(layout)`. Do not create
    per-context descriptor pools. The arena is reset once the slot's fence reaches the completion safe point. This is an
    ordinary pool for transient buffers and images, including samplerless discovery inputs. Only the dedicated bindless
    pool uses update-after-bind.
  - Per-frame-slot persistent descriptor arena: backend-common sets that require stable handles across submissions are
    allocated from the backend's per-slot pool via `allocatePersistentDescriptorSet(layout)`. This is also an ordinary,
    non-update-after-bind pool; bindless sampled-image tables do not live here.
  - `ZVulkanContext` owns the set 0 layout and its immutable samplers for the logical device's lifetime. Sequential
    `ZVulkanDevice` wrappers reuse that layout. Each wrapper owns the index-0 placeholder textures and one dedicated
    bindless descriptor pool sized exactly for all configured frame-executor slots
    (update-after-bind when that optional limit class is selected). The device allocates one bindless table from that pool
    per executor slot. Every Vulkan renderer backend using the device shares the table for a given slot instead of
    reserving another full bindless capacity. Bindless pool construction and update-after-bind reservation are private to
    the device; backends can create only explicitly named ordinary transient or persistent pools.
  - Frame-executor topology is immutable for the Vulkan context/logical-device lifetime. `ZVulkanContext` snapshots the
    startup frame count before physical-device descriptor-budget evaluation; that same value constructs the slot ring,
    bindless table, and descriptor set per slot for every sequential `ZVulkanDevice` wrapper. Changing the flag later does
    not resize a wrapper. Changing the count requires replacing the context/logical device; there is no supported
    frame-ring resize/trim operation.
  - Backend-shared per-frame-slot descriptor sets: Atlas centralizes common descriptor state (lighting UBO, transforms UBOs, OIT SSBOs, and image helper UBO views) in backend-owned descriptor sets allocated from the persistent pool and reused across pipeline contexts. Pipeline contexts should bind these shared sets rather than allocating duplicate “common UBO sets” each submission.
  - Paged volume, planar and slice draws use a dynamic `PageData` uniform at set 2, binding 2. The shader's
    `LEVEL_COUNT` determines its std140 range of 64 header bytes plus 64 bytes per level. The raycaster
    and slice paths share `ImgPageDataUBOStd140::pack`. The shader layout test verifies the header,
    the level stride and the array length controlled by specialization constant 70. The warmup step
    selects a persistent descriptor for each distinct level count in the frame slot. Before recording, the
    backend primes those descriptors against the slot's current uniform buffer. When the arena grows, Atlas
    creates the new buffer while the old handle is still live so the descriptor cache detects the replacement.
    At bind time the dynamic offset plus the declared range must fit in the arena. Even a valid shader read
    can trigger `VUID-vkCmdBindDescriptorSets-pDescriptorSets-01979` if the descriptor spans the whole arena.
  - Frame-completion safe point: the backend defines a frame-slot “completion safe point” (`applyPendingArenaReset`) that is reached after the executor observes a slot fence as complete (slot reuse, explicit waits, and opportunistic pumping after `pollCompletions()`). At that point it:
    - resets per-frame descriptor resources,
    - frees cached draw secondary command buffers that stream eviction or signature replacement detached from lookup (each cached secondary is keyed to one frame slot and remains owned by that slot until its fence completes),
    - drains all “after completion” hooks with a barrier (hooks may run on their own executors),
    - then wakes `awaitCurrentFrameCompletion()` awaiters for the previous generation.
  - Scratch-pool recycling: Vulkan scratch image leases are released only after the submitting frame’s fence signals. The pool defers slot reuse by registering an “after completion” hook at the frame-completion safe point (via `registerAfterCurrentFrameCompletionHook()` through the backend-installed scratch scheduler).
  - Reuse compatible Vulkan scratch slots before allocating more. A larger block-ID attachment set can
    satisfy a smaller request when the formats match. If a compatible release is pending, process frame
    completions and check again before growing the pool.
  - Vulkan scratch leases keep a stable texture identity even when the backing image is absent.
    Check deferred image allocations against the budget when the pass needs the backing.
    Creating a lease alone must leave resident resources undisturbed.
    Collect texture uses in submission order for both new and replayed batches. Command callbacks
    declare their scratch accesses separately. Keep the guard returned by scratch preparation alive
    through recording. Submission pins and scratch leases protect submitted work until its fence signals.
  - Strict Vulkan budgets allow reclamation between independent passes. A background and the geometry
    that immediately loads its color share one target and can submit together. Preserve the geometry
    depth clear and the completion boundary after geometry. Keep independent working sets separate
    so each can fit within the budget.
  - Cold scratch eviction is content-preserving when the slot is still logically leased: after the previous submission fence completes, the pool copies resident attachment contents to host memory, releases the `VkImage` backing, and restores the image from that host backup when a later pass declares that contents are required. A clear/dont-care write may restore only backing memory when the pass overwrites every texture subresource whose contents remain semantically required; a view- or render-area-scoped clear does not make untouched pixels or array layers disposable. If a later pass requires contents and no host/source backup exists, Atlas fails loudly instead of drawing stale data.
  - Linear-script attachment use must describe the first semantic use. A target that will be loaded or sampled needs preserved contents or an earlier declared writer. Raster nodes without batches are skipped, including their load operations. The Vulkan compositor explicitly clears empty base scenes and empty picking layers before use. For background-only OIT staging, the resolve pass owns target initialization.
  - Non-progressive capture/export does not wait between Vulkan filters just to trim scratch. Persistent filter outputs remain leased for the compositor, and reusable scratch texture objects are preserved. If memory pressure or a strict budget requires it, residency recovery evicts cold leased backing memory only at submission safe points while preserving scratch slot and `ZVulkanTexture` identity.
  - When persistent Vulkan compositor targets are resized (output targets, picking target, DDP/WA/WB transparency targets), the compositor waits for the released old target to reach the completion safe point before acquiring the replacement. This prevents old and new large render targets from coexisting during tiled export edge/full-tile size changes.
  - Tiled export also calls the Vulkan scratch reclaim path at tile boundaries. This waits for in-flight tile work to reach completion safe points so released scratch slots can be reused across tiles; active/current-tile resources remain protected.
  - Shared fullscreen quad: use `Z3DRendererVulkanBackend::fullscreenQuadVertexBuffer()` in full-screen passes (background, copy, blend, glow) instead of creating per-context VBOs.
  - Vulkan descriptor guardrails:
    - Cache buffer bindings by allocation identity and range. A replacement can reuse the same Vulkan handle.
    - No `vkUpdateDescriptorSets` during command-buffer recording. All pool-backed descriptor writes happen in the `beginRender()` pre-record phase (after the frame-slot completion safe point, before `vk::CommandBuffer::begin()`).
    - `vkCmdPushDescriptorSetKHR` is permitted only for an explicitly documented push-descriptor layout. It records command-buffer-local descriptor state and does not mutate a pool-backed descriptor set.
    - Sampled-image inputs are normally bindless (set=0). Register textures into the device-owned table for the current executor slot
      during the pre-record phase and pass indices via push constants / UBOs; do not bind per-pass sampled-image descriptor
      sets. The capability-selected PPLL opaque-depth binding described under Transparency Methods, the dense
      single-channel slice binding described under Slices Path, and the layer-array merge depth binding described under
      Compositor Integration are the push-descriptor exceptions. Table indices and generations are slot-local even though
      all backends share the slot table.
    - Per-draw variation must use dynamic UBO offsets and push constants; do not allocate/update per-draw descriptor sets.
    - Bindless sampled-image tables use `VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE` (not combined image samplers). Sampler state is provided via immutable samplers in the set 0 layout (see `Resources/shader/vulkan/include/bindless.glslinc`): linear clamp for 2D/2D-array sampling, linear border-zero for 3D image volumes/caches, and nearest clamp for integer fetches.
    - Never free descriptor sets individually. Rely on per-frame pool reset for transient descriptor arenas; backend
      persistent pools and the device-owned bindless pool live until their owner is torn down. Clear any retained per-frame
      descriptor wrappers before reset (the backend handles this at the completion safe point).

ImgRaycaster Vulkan

- Payloads are POD-only: the Vulkan raycaster no longer carries a `Z3DImgRaycasterRenderer*` in `ImgRaycasterPayload`.
  - Transfer functions are provided directly in the payload as `const std::vector<Z3DTransferFunction*>* transferFunctions`.
  - Vulkan caches per-channel transfer LUT textures by `(generation,width)` and only re-uploads when either changes (mirrors the ImgSlice colormap path).
  - Progressive bookkeeping is outside the Vulkan pipeline context. The context computes whether a progressive round finished and the backend calls back to the renderer using a stable `streamKey` identity to finalize (`finalizeProgressiveRound`).
  - GL paths are unchanged.
- On backend switch, `Z3DRendererBase::releaseBackendResources()` clears renderer caches; `Z3DImgFilter::switchRendererBackend` releases GL volume resources when switching to Vulkan.
  - Post‑fence CPU work that must run after submission completion callbacks (e.g., Block‑ID compaction parsing that assumes residency unpins have drained) should await the backend’s frame‑completion safe point (`applyPendingArenaReset`, pumped when the backend observes fence completion). This preserves ordering without depending on frame-slot reuse when `maxFramesInFlight > 1`.

Threading Model

- UI thread: widgets (`Z3DCanvas`, main window), menu actions, docks, drag-and-drop.
- Rendering thread: all engine code, rendering parameters, compositor, and object views.
- Vulkan logical-device ownership is rendering-thread-only. `ZVulkanDevice` captures its owner thread and hard-checks
  descriptor accounting, bindless mutation/retirement, frame-executor access, ordinary pool construction, and teardown.
  The checks intentionally replace partial mutex/atomic protection: bindless table operations are not a cross-thread API.
  Retained bindless-table references and every `ZVulkanFrameExecutor::ActiveFrame` operation repeat the owner check rather
  than relying on the checked device accessor. The executor counts live frame leases and refuses teardown while any remain,
  preventing an escaped lease from retaining a dangling executor pointer.
  One `ZVulkanContext` permits exactly one live `ZVulkanDevice` wrapper for its logical `vk::Device`, which makes device-
  global descriptor accounting unambiguous. Destroy that wrapper before the context; create another only after the first
  has fully drained and been destroyed.
- Cross-thread rules:
  - Do not manipulate engine or parameter QObjects directly from UI.
  - Use `QMetaObject::invokeMethod` to post to engine thread; use `Qt::BlockingQueuedConnection` if you must wait.
  - For parameter changes, queue to the parameter’s owning thread (see `ZParameterAnimation::setCurrentTime`).
  - For coroutine-based flows, prefer the engine’s render-thread executor:
    - `Z3DRenderingEngine::renderThreadExecutor()` provides a `ZQtExecutor` (a `folly::Executor`) that schedules onto the engine thread via Qt event posting.
    - Pipeline contexts and Vulkan backend code should use `currentRenderThreadExecutorKeepAlive(...)` at call sites that need a keep-alive token for `co_withExecutor(...)`.
    - Teardown: `Z3DRenderingEngine::drainVulkanFrameExecutorForTeardown()` must run on the engine thread before quitting it so fence-gated continuations can complete deterministically.
    - A noncanonical Vulkan participant owns a dedicated `QThread`, a dispatcher/executor target on that thread, and a complete
      rendering engine whose `ZQtExecutor` is local to that engine thread. The canonical engine remains on its existing
      rendering thread and participates there whenever it belongs to the effective pool. Interactive regional pools always
      include it; exact fixed-capture pools may not. Engine QObjects and native device resources stay on their owning
      participant thread.
  - UI-thread coroutine continuations should use a UI-owned executor:
    - `ZDoc::uiThreadExecutor()` / `uiThreadExecutorKeepAlive(...)` provide a `ZQtExecutor` pinned to the document’s UI-thread affinity for one-shot view/doc continuations.
    - Awaiting `co_withExecutor(doc.uiThreadExecutorKeepAlive(...), ...)` from a tracked background task is only safe when shutdown will not cancel-and-join that task from the UI thread. If the UI thread drains the task scope during close, a task that must resume on the UI thread before it can finish can deadlock shutdown.
    - Keep render-thread executor usage scoped to engine/render code; do not route UI work through `currentRenderThreadExecutorKeepAlive(...)`.

Background Tasks (UI)

- Long-running CPU/network/file work must not block the UI thread.
- Atlas tracks background work via `ZBackgroundTaskManager` (the Tasks panel) and runs Atlas-owned jobs on `nim::getAtlasBackgroundExecutor()` by default.
- Blocking remote-I/O adapter hops that belong to those jobs should stay on the same Atlas background executor; otherwise a Neuroglancer load can still contend on `folly::getGlobalCPUExecutor()` internally even if the outer job was isolated.
- For one-shot UI workflows that need a background step followed by a UI continuation, prefer spawning through `ZBackgroundTaskManager` and then `co_withExecutor(doc.uiThreadExecutorKeepAlive(...), ...)` for the UI hop.
- For tracked jobs that may be cancelled and joined from the UI thread during shutdown, do not await the UI hop from the background coroutine body. Prefer `ZBackgroundJobOutcome::uiCallback` or a queued `QMetaObject::invokeMethod(...)` post so the background task can finish without needing the UI thread to resume it.
- When a one-shot UI workflow should be user-cancellable in the Tasks panel, prefer `startBackgroundJob(...)` so the job owns a `folly::CancellationSource` and the cancel button can drive `co_withCancellation(...)` through the async work.
- Detached coroutines spawned through `ZBackgroundTaskManager::spawnDetachedTask(...)` also participate in shutdown cancellation now. They inherit a shared cancellation token from the manager, so any remote-I/O code on that path should observe `co_current_cancellation_token` (or an explicitly threaded token) and exit promptly when the document closes.
- In particular, progressive Neuroglancer fan-out workers must treat cancellation as terminal shutdown state. Once the manager requests cancellation, workers should stop taking new tiles and source-level chunk readers should checkpoint before mutating shared caches so close drains only work that was already unavoidable.
- When a Neuroglancer source already depends on coroutine-capable remote I/O, prefer adding source-level `Task` entry points (for example `openAsync()` / `load*Async()`) and keep any synchronous wait at the outer worker-thread boundary where that does not regress established UX. If you need to compare an alternative batching strategy, put it behind a flag first instead of silently changing the default streaming/fan-out behavior.
- `ZNeuroglancerPrecomputedSegmentProperties`, `ZNeuroglancerPrecomputedAnnotationsSource`, `ZNeuroglancerPrecomputedMeshSource`, `ZNeuroglancerPrecomputedSkeletonSource`, and `ZNeuroglancerPrecomputedVolume` expose coroutine entry points for metadata/relationship/mesh/skeleton/volume work. Prefer those async entry points from coroutine-based code, but keep synchronous compatibility boundaries when the UI depends on incremental tile arrival or other existing behavior.
- Progressive Neuroglancer spatial annotations now follow the same coroutine-first pattern, but with a streaming boundary:
  - `ZNeuroglancerPrecomputedAnnotationsSource::streamAnnotationsIntersectingVoxelBoxAsync(...)` is the source of truth for spatial-index streaming.
  - `ZImgView` consumes that `AsyncGenerator` from a tracked `startBackgroundJob(...)` task, updates task progress/messages as cells are visited, and posts each batch back to the UI thread with queued Qt calls.
  - The background job does not await those UI updates. This keeps the progressive per-batch UI behavior, lets cancellation propagate into the underlying token-aware remote I/O, and avoids shutdown deadlocks where the UI thread would otherwise wait on a task that is itself waiting to resume on the UI thread.
- Cancellation is only effective if the lower layers honor the propagated token. Moving a call site from `blockingWait(...)` to a coroutine wrapper is not enough by itself; the source/task path must suspend on token-aware async I/O or explicitly check the token between CPU-bound steps.

Preferred “Process + Dialog” pattern (used by puncta detection, stitching, registration, chromatic correction, and auto trace):

1. Implement a `ZImgProcess` worker (in `src/img/`):
  - Implement `doWork()` (synchronous body; runs on a background thread).
  - Honor cancellation: check `m_cancellationToken` at safe points (e.g. `maybeCancel(m_cancellationToken)`).
  - Report progress when possible via `reportProgress(...)` (wired to Tasks UI through `setProgressCallback(...)`).
  - Use `setLogFile(...)` and `LOG(...)` for per-run logs.

2. Implement a `ZImgProcessDialog` (in `src/atlas/`) that configures the worker:
  - Implement `createWorkerSpec()` to validate UI state and return a `WorkerSpec`.
  - `WorkerSpec::makeWorker` must not capture UI widgets.
  - Optional `WorkerSpec::onSuccessUi(doc, task)` loads output objects (e.g. load output image/SWC) and updates the task message/state.
  - The base `ZImgProcessDialog` starts the worker via `startBackgroundJob(...)`, so it is cancellable and visible in Tasks.

3. Wire the action entry point to `dialog.exec()` (no custom threading glue in docs).

Blocked auto trace specifics:
- The blocked auto trace manifest is part of the worker contract. Resume is allowed only when `dataset_id` matches the
  exact `ZImgSource` JSON plus the persisted channel/time, downsample ratio, `z_scale`, dataset shape, block geometry,
  preprocessing mode, and effective trace config.
- The GUI worker and the CLI worker now expose the same blocked tracing contract. For file-backed datasets, the CLI path
  constructs ROI reads directly from `ZImgSource(path, region)` so blocked tracing can be exercised end to end outside
  the background-task UI layer.
- ROI providers for blocked auto trace must distinguish `AllZero` from failure. A valid all-zero ROI can be committed;
  unavailable/network-failed ROIs must throw so the block is retried instead of being marked visited.
- Blocked auto trace ROI reads bypass `ZImgRegionCache` on both lookup and insert. The worker preprocesses the returned
  ROI in place, so this path must only use uncached assembled regions.
- Blocked recovery seed extraction must apply the same block-local screening rules as the main pass before sorting:
  remove noisy seeds first, then exclude seeds that land in the halo outside the core block.
- The resumable session SWC remains append-only in tracing coordinates. Cross-block continuity uses exact
  `attachSwcNodeId` continuation tasks, while fresh seed-started chains try an ROI-aware interactive-style host attach
  against the current global SWC. Final output keeps the forest shape and then applies the SWC postprocess
  pipeline before writing `result.swc`.
- Each blocked-trace commit directory is self-contained for resume. Besides the commit delta, Atlas persists a full SWC
  snapshot plus the full visited-block snapshot, so resume can continue from the highest loadable commit even if other
  commit directories are missing or corrupted.

Lower-level usage:
- If an operation is not naturally expressed as a `ZImgProcess`, call `startBackgroundJob(ZDoc&, ZBackgroundJobSpec)` directly.

Pointer Nullability Contract

- Default non-null: treat all pointer and smart-pointer parameters as required (non-null) unless explicitly marked as nullable.
- Entry checks only: validate required pointers once at function entry with `CHECK(ptr)` (or `CHECK(ptr != nullptr)`), then use directly without `if (!ptr)` branches.
 - Explicitly nullable: annotate nullable parameters with `/*nullable*/` in the declaration. Optionally add a short preceding comment noting which parameters/return values are nullable. Handle the null path deliberately. No Doxygen is required.
- Smart pointers: apply the same rules. Required `std::unique_ptr<T>&` / `std::shared_ptr<T> const&` must pass `CHECK(ptr)`; nullable variants must be annotated `/*nullable*/`.
- Prefer `std::optional<T>` for value-semantics optional data; for non-owning optional references, prefer `/*nullable*/ T*`.

Examples

```cpp
// Required pointer: check once, then use directly
void renderPass(Z3DRendererBase* renderer, const ZScene* scene) {
  CHECK(renderer);
  CHECK(scene);
  renderer->beginPass(*scene);
}

// Explicitly nullable: annotation + deliberate handling
void setLabel(Z3DCanvas* canvas, /*nullable*/ const char* text) {
  CHECK(canvas);
  if (!text) return;  // documented nullable
  canvas->setStatusText(text);
}

// Smart pointer parameter with required contract
void attachTexture(const std::shared_ptr<ZTexture>& tex) {
  CHECK(tex);
  bindTexture(*tex);
}
```

Optional comment style (when a signature is crowded or readability benefits):

```cpp
// Nullable: text
void setLabel(Z3DCanvas* canvas, /*nullable*/ const char* text);
```

This mirrors the Coding Standards in `AGENTS.md` and helps simplify control flow while catching contract violations early.

Scene Load/Save (JSON)

- Desktop loading and still export use `ZSceneJsonIO::readViews` after `ZDoc::read` maps saved IDs to live objects.
  Apply 3D settings on the rendering thread after the corresponding object additions. A 2D-only object has no
  3D view to wait for. Closing a desktop view cancels any wait for that view.
- Save: UI collects 2D and 3D view JSON via direct 2D calls and engine-thread `write` calls (`BlockingQueuedConnection`).

Animation System

- A `Z3DAnimation` binds to the engine (view) and maintains timelines (`ZParameterAnimation` keys) for parameters (global: camera, etc.; object-specific).
- Camera keys include field of view. Apply it at both endpoints as well as between keys so seeking and
  alternating tile traversal reproduce the same framing. The receiving view owns viewport and clipping.
- Binding and updates:
  - `ZAnimation::rebindView()` obtains parameter lists via `Z3DRenderingEngine::parametersOfViewSetting(id)` on the engine thread and binds animations without crossing QObject ownership.
  - `ZAnimation::tryLinkAnimationWith(id)` binds late objects and applies `m_currentTime` to their parameters immediately.
  - `ZParameterAnimation::setCurrentTime()` posts updates to the parameter’s thread.

Compositor and Rendering

- `Z3DCompositor` orchestrates geometry/image filters and render targets; supports transparency methods and axis/background.
- `Z3DRenderingEngine` owns a linear filter pipeline (object filters feeding the compositor) and drives progressive updates each frame.
- Picking color and depth can be reused together when every participating geometry filter opts in and the view,
  target and picking IDs are unchanged. An opted-in filter must invalidate picking on every geometry change, even
  when a display-only edit has already scheduled a redraw. Keep picking IDs stable when skipping offscreen draws.
- During volume refinement, reuse opaque color and depth together only while the same static geometry contributes.
  An appearance edit must invalidate both attachments even when picking remains valid and a redraw is already pending.
- For static mesh draws, test the complete local bounds using the vertex shader's transforms and viewport crop.
  Keep geometry that touches an edge or crosses the eye plane. Leave layer routing and streaming LOD selection
  independent of this test.
- `Z3DGlobalParameters` holds camera, lights, fog, global cuts, and device pixel ratio. It also owns the engine-local
  renderer view/scene state and carries the scratch-pool reference used by that physical pipeline.
- `Z3DRenderingEngine` owns the scratch pool before constructing global parameters or filters. Its member lifetime order
  guarantees that filters, the compositor, and global parameters are destroyed before the pool. Renderer code receives
  this concrete pool by reference; it must not rediscover a mutable process-global pool while rendering.
- A noncanonical Vulkan worker is an ordinary complete engine with its own compositor, scratch pool, object views,
  filters, progressive state, engine/filter-local caches, render-thread `ZQtExecutor`, and native Vulkan resources. The
  canonical engine and worker engines refer to the same document-owned objects and packs, but each engine and logical
  device remains on its own rendering thread and owns a separate `ZVulkanFrameExecutor`. Engines do not share live filter
  QObjects or native Vulkan resources. Each participant owns its color and depth targets. Desktop screenshots and
  interactive regions also retain picking targets. Dedicated command-line scene and animation exports skip picking.
  The canonical engine owns all Qt input dispatch, gesture state, camera changes, and document mutations under the full
  camera frustum. Regional workers render the complete color pipeline for their regions and service synchronous read-only
  queries against their last completed depth and picking targets. Ordinary picking queries start in logical canvas
  coordinates and are routed to the participant that owns the corresponding physical pixel. Volume-depth queries preserve
  the image filter's physical-input sampling convention and return the exact sampled full-frame pixel and physical extent
  used for unprojection. Worker-local invalidation is queued to the canonical engine, which makes those queries unavailable
  and posts the ordinary render update; worker rendering errors are forwarded through the canonical diagnostic signal.
  After readback publication, the worker pool queues an attached presentation source and fixed-region geometry to the
  canvas; it does not copy or retain a presentation image. Fixed-capture results are guard-free tile images pasted into a
  save-oriented CPU frame. The assembled capture frame is not written back into canonical compositor ready buffers.
  Mesh-export preparation is scoped to a complete capture batch. `Z3DGpuInfo` remains the process-global
  capability record published by the canonical engine, so volume planning that reads it applies the canonical resource plan
  to every worker. Compatible worker selection rejects devices whose planning-relevant texture, array-layer, or GPU-memory
  limits are below that record. Selecting the least-capable adapter as canonical is the conservative configuration for a
  heterogeneous set.
- Every worker context uses the configured `--atlas_vk_frames_in_flight` count. A lane permits one outstanding export tile
  or one active interactive regional submission, while the engine remains free to pipeline its internal Vulkan submissions
  through its ordinary frame slots.

Global Cut Mode (Binding)

- The global X/Y/Z cuts no longer infer intent from equality with min/max. Each axis has an explicit mode parameter (UI label: “Global X/Y/Z Cut Mode”) stored in `Z3DGlobalParameters`:
  - Absolute: hold absolute values; clamp to new bounds.
    - newLower = clamp(oldLower, min, max)
    - newUpper = clamp(oldUpper, min, max)
  - Track Edges: pin lower/upper edge independently via booleans (UI: “Global X/Y/Z Cut Pin Lower/Pin Upper”).
    - newLower = (PinLower ? min : clamp(oldLower, min, max))
    - newUpper = (PinUpper ? max : clamp(oldUpper, min, max))
  - Normalized [0..1]: store fractional endpoints f0,f1 and recompute.
    - newLower = min + (max − min) · f0
    - newUpper = min + (max − min) · f1
- Engine path: `Z3DRenderingEngine::updateBoundBox()` calls `Z3DGlobalParameters::applyBoundsForCuts(...)` to re-evaluate cuts deterministically when the scene bounds change.
- Defaults: Track Edges ON for both endpoints, which follows min/max and shows full range.
- Serialization: binding mode, toggles, and normalized spans persist with scenes.
- Invariants: Bounds are validated upstream; span parameters handle clamping and ordering.

Vulkan Notes

- Backend selection is a session-level switch. GL remains supported; Vulkan is the preferred backend for parity.
- Validate the requested backend before releasing the active one. OpenGL needs a current, supported context.
  Vulkan needs both a context and a device. If a switch fails, restore the active backend and its transparency
  options before reporting the error. Stop startup if no backend can initialize.
- Renderers expose backend‑neutral batch data via `enqueueRenderBatches`; Vulkan records via the explicit entry points in `Z3DRendererBase` (no implicit frame begin/end).
- Per-eye `Z3DScratchResourcePool` leases stay with each filter. Vulkan dynamic rendering targets are expressed via `RendererFrameState::ActiveSurface` and set with `setActiveSurfaceWithLoadStore(...)` at the call site.
- Keep renderer parameters persistent at the filter; renderer objects hold transient GPU resources only.
- Naming convention: cross‑backend code uses `Z3D*`; Vulkan-only uses `ZVulkan*`.
- `Z3DRendererBase` is constructed with one concrete scratch-pool reference. A Vulkan backend is then constructed with that
  same pool and its already-bound `ZVulkanDevice`; both references are immutable for the backend lifetime. Backend switches
  destroy the old backend and construct a new one instead of retargeting an existing backend.
- A non-empty scratch lease records its creating pool. Converting a lease to a Vulkan surface checks pool ownership, and
  native texture/buffer realization checks the creating device. Keep these checks at acquisition/realization or cache-change
  boundaries. Per-draw hot paths contain no device routing or ownership lookup.
- Vulkan converts the final image to a color-only RGBA8 target for readback. Scene depth and picking remain on
  their own targets.
- `ReadbackCompletionPolicy` is independent of progressive/final render quality. The direct path uses
  `FollowRenderQuality`, which preserves asynchronous progressive readback and completion-waiting final readback. A worker
  tile uses `ReturnAfterSubmit`. Between completion polls, a worker can wait on any submitted fence
  with one timeout shared by all slots. Only the poll retires submissions and runs completion hooks.
  Synchronous readback can write into caller-owned memory. Even if another completion callback
  fails, finish the awaited submission's hooks before propagating the error or cancellation.
  A lane must collect the expected frame token for every requested eye before it changes regions,
  accepts a new tile or stops for cancellation.
- Vulkan geometry cuts use the captured local and global planes. Each corner of a sphere quad
  tests the same center, and each corner of a screen-aligned cone tests the same midpoint.
  Reject the entire quad before projection. For geometry with distinct cut points per vertex,
  including the box-based cone, keep both `gl_ClipDistance` and the fragment-stage fallback.
- Attachment end-of-pass usage must be explicit for Vulkan:
  - `AttachmentDesc::finalUse` is the backend-neutral signal describing how a produced attachment will be used after the pass (`RenderTarget`, `Sampled`, `TransferSrc`, `General`). `Unspecified` is a hard `CHECK` in Vulkan to avoid implicit layout assumptions.
  - The Vulkan backend derives `ZVulkanRenderingSegmentSpec` final layouts directly from `finalUse` to avoid label/shader-hook heuristics, which were a common source of state leakage (wrong params / flicker).
- Cross-pass image usage must be explicit for Vulkan:
  - `BackendPassDesc::externalImageUses` lists images a pass will access that are not bound as render-target attachments (sampled inputs for fullscreen compositing, storage/transfer ops, etc.).
  - Each use declares an `ExternalImageUseKind` (SampledRead, Storage*, Transfer*, General) and an `ExternalImageAspectHint` (Color/Depth/Stencil). Vulkan does not infer depth/stencil sampling layouts from formats; `Unspecified` is a hard `CHECK`.
  - The Vulkan backend transitions these images to the required layouts before recording the batch; renderers/compositor populate this metadata (including shader-hook driven inputs like DDP peel pings).
  - Invariant: external uses must not reference an image that is also bound as an active attachment in the same pass (no read-while-write feedback loop); this is enforced with a hard `CHECK`.
- Cross-pass buffer usage must be explicit for Vulkan:
  - `BackendPassDesc::externalBufferUses` lists buffers a pass will access that are not otherwise managed as part of the backend’s pass recording (scratch buffers shared across multiple passes, transfer staging, etc.).
  - The Vulkan backend inserts `vkCmdPipelineBarrier2` buffer barriers based on `ExternalBufferUseKind` (UniformRead, Storage*, Transfer*, General).
  - `ExternalBufferUseKind::Unspecified` is a hard `CHECK` to avoid implicit dependencies.
  - `CHECK`s enforce that declared buffer use kinds match the underlying Vulkan buffer usage flags (e.g., Storage* requires `VK_BUFFER_USAGE_STORAGE_BUFFER_BIT`).
- Texture upload final layouts must be explicit for Vulkan:
  - `ZVulkanTexture::UploadRegion::finalLayout` defaults to `vk::ImageLayout::eUndefined` and is a hard `CHECK` in `uploadSubImage` / `uploadData`.
  - Call sites must pass the intended post-upload layout (typically `eShaderReadOnlyOptimal` for sampled color images; `eDepthReadOnlyOptimal` when preparing depth for sampling) instead of relying on implicit defaults.
- Enforcement (fail-fast correctness):
  - Atlas supports both descriptor validity classes explicitly. When sampled-image update-after-bind is enabled, only the
    device-owned bindless set, layout, and dedicated pool use it, so their large arrays are accounted against descriptor-
    indexing limits. On the legacy path, any set-0 write advances a set-wide command-buffer compatibility generation.
    Backend transient and persistent pools remain ordinary pools. Both paths still treat pool-backed descriptor writes during recording
    as invariant violations (hard `CHECK` in `ZVulkanDescriptorSet` and `ZVulkanBindlessDescriptorSet`).
- Vulkan residency broker (`ZVulkanResidencyManager`):
  - `ZVulkanDevice` owns one device-level broker that coordinates Vulkan memory pressure across allocation classes instead of leaving each pipeline context to make local decisions. Large allocation wrappers ask the broker before over-budget allocations and retry once after broker reclaim if VMA still fails.
  - Resource classes are explicit: completed transient upload pages, free scratch backing, static geometry, dense R8 2D/3D image textures, paged R8 image caches, readback staging, and non-evictable compositor/attachment-style requests. Providers register callbacks with the broker; render code continues to request normal textures/buffers through backend helpers.
  - Return temporary targets to the pool as soon as their last consumer has submitted work. The pool gates
    reuse on GPU completion. Vulkan discovery and raycasting start each channel from zero. Only subsequent
    rounds sample the previous accumulator while writing to a second one. Budget for both when checking
    export capacity. Keep the merged output for the compositor. Interactive previews can reuse their channel
    layers across camera moves. Blocking captures can share those layers between volumes.
  - The broker tries free scratch and unpinned image caches before static geometry. See
    `ZVulkanResidencyManager::reclaimMemory` for the allocation order. Backing up leased scratch to the host
    is a last resort because it can require large readbacks.
  - When a pass cannot fit a strict budget, request export subdivision before recording the pass.
    Count only resources needed simultaneously. Never retry a failed GPU submission as a smaller tile.
  - Managed textures include paged R8 `imageCache` textures, page directories, page tables and dense R8 3D
    previews. Dense previews restore from the owning `Z3DImg` channel image and generation. Page metadata
    restores from its cache views.
  - Paged images retain a sparse CPU copy of uploaded R8 blocks. Eviction releases device backing and clears
    page mappings without a GPU readback. Each logical block retains one conversion. Atlas can reuse it across
    mapping changes when the channel display range, level sampling scale and padded extent still match.
    A mismatch goes through the normal `ZImgPack` read path and the next upload replaces that copy.
  - Any texture/buffer used by a submitted command buffer must be pinned or otherwise protected until the submission fence reaches the backend completion safe point. Dense volumes and paged image caches are pinned by the image pipeline contexts; paged-image metadata is pinned during beginRender pre-record warmup as well as command recording; static arena segments are pinned by static slices; scratch backings are protected by pass hot-set residency and may be evicted only after the safe point.
  - Command-line 3D export drains the completion safe point after each Vulkan image-filter submission and trims free scratch backing only when device remains over budget, while preserving the asynchronous scheduling used by interactive rendering.
  - Static geometry promotion is optional. With the default advisory budget, Atlas can reclaim cold resources before growing the static arena. Under a strict budget, reuse space in resident segments first. Grow the vertex and index arenas independently and charge the full size of each new segment, including the first. Optional promotion can reclaim other static geometry only. If it cannot fit, draw from the upload buffers.
  - By default, the broker budget comes from `VK_EXT_memory_budget` (queried via VMA) when available; otherwise eviction is driven by allocation failures. Pre-allocation reclaim targets the projected over-budget bytes plus a small bounded hysteresis margin. Managed textures only pre-reclaim when a residency transition will actually allocate/recreate a `VkImage`; lookup of an already-resident texture must not perturb the broker. Host-visible readback/staging and transient-upload allocations remain broker-accounted and reclaimable, but normal pre-allocation budget walks skip them so small transfer buffers do not evict sampled images before every upload/download; allocation-failure retry still invokes the broker.
  - Upload and readback staging use separate VMA pools because their CPU access patterns differ. Upload staging uses host-visible coherent memory for CPU writes into GPU transfer sources. Readback staging prefers host-visible coherent cached memory for CPU reads after the submission fence signals, and falls back to coherent-only memory on devices that do not expose a cached coherent host type.
  - Immediate texture uploads share one device-owned staging buffer. `executeImmediate()`, dense restores
    and metadata uploads remain synchronous. Only paged R8 fills can defer a wait across batches.
  - The automatic Vulkan budget guides reclamation. An explicit [device memory limit](USER_GUIDE.md#122-command-line-flags)
    applies to Atlas-managed device-local resources. Driver-private allocations and host staging are outside this
    accounting. Strict mode also disables GPU timestamp queries. Check the working set before submission when
    a smaller region can help. Once command recording has started, submission failures must propagate.
  - `Z3DImgFilter` snapshots the owning device’s effective broker budget at image creation and backend
    switches. `Z3DPagingCacheBudget` selects the tier from the lower of canonical physical capacity and that
    budget, then limits each grid independently by `maxMemoryAllocationSize`. `ZVulkanTexture` checks padded
    memory requirements for the R8 cache and RGBA32UI metadata before allocation. The broker enforces strict
    budgets across the entire working set when the textures become resident. Preflight uses the configured
    ceiling. After a whole-cache eviction, a channel can use a [smaller R8 grid](Atlas_Image_Paging_and_Progressive_Rendering.md).
    Use `imageCacheSize(channel)` for uploads and sampling. Backend switches rebuild all channel mappings.
  - Allocation-failure logs include the request class, requested bytes, VMA usage/budget, broker memory grouped by class, and provider/managed-resource labels. Keep new large Vulkan allocation owners behind broker providers instead of adding one-off local retry loops.

Vulkan Pipeline Invariants

- Dynamic rendering is used; a new segment is begun only when attachment sets change.
- Graphics pipeline keys include attachment formats: `colorFormats[]` and optional `depthFormat` are part of the key in all Vulkan pipeline contexts to avoid layout mismatches.
- `ZVulkanPipeline` is the single graphics-pipeline configuration implementation. Pipeline contexts keep their shader
  and pipeline instances context-local, cache them by the complete pipeline key, and destroy each pipeline before the
  shader modules used to create it. `ZVulkanPipeline` owns copies of vertex binding and attribute descriptions, so
  contexts may safely build those descriptions in cache-miss-local arrays. Do not add a parallel graphics-state model
  unless representative simple and complex contexts demonstrate a material reduction in total and per-pipeline code.
- Use `ZVulkanContext::pipelineCache()` when creating graphics and compute pipelines. This shares driver
  compilation data in memory for the lifetime of one logical device. Pipeline instances remain local to their owners.
- `ZVulkanPipelineCommandRecorder` remains the single draw/dispatch encoder.
- Composite/resolve passes (DDP final, WA resolve, WB resolve) must write to exactly one color attachment; depth is disabled in the pipeline and no depth attachment is bound.
- Texture-copy passes that do not propagate depth (for example the final RGBA8 readback copy) must use the no-depth copy variant: no destination depth attachment, no source depth descriptor lookup, `VK_FORMAT_UNDEFINED` depth pipeline format, depth test/write disabled, and a fragment shader with no `FragDepth` output.
- Pool-backed descriptor-set writes during command-buffer recording are forbidden. Ordinary descriptor sets must be primed before recording begins; per-draw variation normally uses dynamic offsets and bindless indices. Explicitly documented push-descriptor layouts record command-buffer-local state instead.
- Dynamic UBO arena (Vulkan): all per‑draw UBOs are suballocated from a per‑frame, host‑visible "uniform arena" buffer. Capacity is fixed for the frame; exceeding it is a hard CHECK. The backend provisions a baseline capacity (default 256 KiB) and will pre‑size above it when needed (based on a cheap pre‑record estimate). Growth within a frame is not supported (would invalidate already‑bound descriptors).
- Vulkan geometry uploads use mapped pages owned by each frame slot. Keep active pages alive until the
  submission completes. An empty slot can take a completed pool on its first upload when no submissions
  are in flight. Never wait for this reuse. Allocation retries may reclaim spare pages. Release mappings
  before replacing or destroying their buffers, including uniform buffers.
  - Under a strict budget, start with small pages and grow with bytes already uploaded in the submission.
    Extra space for later groups is optional. Retry with just the required size if allocation or mapping fails.
  - Segmentation and upload pages share the device's buffer and allocation limits. A reservation is a hint.
    A group that cannot fit on one page can still upload its individual streams across several pages.
  - A required nonempty upload must succeed during recording. Propagate failure through the unsubmitted-frame
    abort path so a capture cannot report success with missing geometry. Do not retry a partially recorded frame.
- Renderer-owned geometry segmentation: large geometry payloads should be segmented at the renderer / `RenderBatch` level.
  - Backends publish a hard `maxMonolithicGeometryStreamBytes()` limit. This is a correctness guard.
  - Renderers should own a lazy segmentation plan per active backend capability set. The canonical source data stays untouched; backend switch invalidates only the derived plan and rebuilds it on first use for the new backend.
  - The common case must stay on a pass-through fast path: if no physical split is required and the full payload already fits one batch, renderers should keep using the original source vectors directly and emit exactly one segment with ordinal `0`.
  - Physical mesh splitting and batch packing are one renderer-owned policy. The normal mesh target is a preferred triangle budget chosen for throughput/UX; if a single mesh unit is too large, split it once into preferred mesh units first, then pack those units into one or more `RenderBatch` segments toward that preferred budget.
  - Split pieces preserve triangle order and attribute seams. Reuse vertices by source index only when normals are complete. Keep separate corners when the renderer will generate normals after splitting, so adjacent faces retain flat shading.
  - Preferred segment budgets are user-tunable Abseil flags/settings. Current knobs are:
    - `--atlas_mesh_preferred_triangle_budget_per_segment`
    - `--atlas_sphere_preferred_instance_budget_per_segment`
    - `--atlas_cone_preferred_instance_budget_per_segment`
    - `--atlas_ellipsoid_preferred_instance_budget_per_segment`
    - `--atlas_line_preferred_segment_budget_per_segment`
  - Sphere, cone and ellipsoid budgets count logical shapes, independent of GPU grouping. Line budgets count logical segments, including adjacent pairs in a strip.
  - The backend hard byte limit remains a validator/backstop. If a preferred mesh unit or packed batch would still exceed `maxMonolithicGeometryStreamBytes()`, the renderer must split further rather than hand Vulkan an oversized monolithic stream.
  - Vulkan treats those renderer-emitted segments as the authoritative upload/promote unit. The backend may still validate that a segment fits its hard limit, but normal operation should not pay for a second round of backend-local splitting.
  - Segmented payloads must carry a stable segment ordinal alongside `streamKey` so Vulkan static caches, pending upload reuse, and secondary caches do not alias different segments from the same renderer.
- Shared geometry stream-cache policy (Vulkan): stream-cache lifetime, pending-upload reuse, in-flight static-copy tracking, and pressure-eviction epochs are centralized in `ZVulkanStreamCacheCoordinator` plus `ZVulkanStaticStreamUsageTracker`.
  - Internal submissions share a cache epoch for the whole logical frame. Under a strict budget a required scratch target can reclaim completed geometry from that epoch before recording, with no static buffers pinned by the submission and no work in flight.
  - Protect a stream while updating its cache entries. Allocating a vertex or index buffer can synchronously trigger eviction of all segments of that stream, including a replacement under construction.
  - A filter can forward its draws to the compositor. On primitive destruction the device queues eviction for
    every backend that recorded the stream. Each consumer drains its own queue before recording again,
    since a new primitive can reuse both the address and the generation counters.
  - Keep live uniform offsets stable for cached draws. Retire a stream's transform and material
    offsets together with its cached commands. Reuse them only after the owning frame slot's
    fence completes, including when memory pressure evicts a stream during recording.
  - Mesh builds its richer active/replacement static state on top of those shared utilities via `ZVulkanMeshStreamCoordinator`.
  - Cone, sphere, ellipsoid, and line contexts use the same shared utilities directly for their geometry/appearance cache families. Keep new Vulkan geometry upload/promotion policy in the shared coordinators instead of reintroducing per-context ad hoc maps.
  - Static cache eviction is a broker resource class. Eviction only changes cache/promote state; source geometry remains owned by documents/renderers, so rendering correctness must not depend on a stream staying promoted.
- Mesh static promotion cache (Vulkan): promoted mesh SoA buffers are keyed by immutable stream identity (`streamKey`) plus vertex payload layout (`colorSource`).
  - Replacing a mesh invalidates its vertex colors and texture coordinates along with its positions, normals and
    indices. Single-color and picking values belong to the draw and can change without a geometry upload.
  - Allocate transient slices normally. Skip packing only when the same stream, layout, counts and generations
    occupy the same range on one completed upload page on consecutive uses. Never retain a transient binding
    across submissions. Rebuild draw parameters and advance pending static copies on every reuse.
  - For non-progressive tiled exports, transformed mesh batches that fit on one device-local upload page
    can draw directly from that page. Keep existing static buffers and their replacements on the normal path.
  - Multipass geometry must agree on coverage and depth across passes. Keep the original mesh
    vertex programs together for peeling and per-pixel lists. Use one vertex program per proxy
    shape across all passes and cut states. A cut that retains all primitives must preserve
    coverage and depth.
  - Only vertex-colored meshes need a color per vertex. Uniform and textured meshes use one placeholder
    for the declared color input. Keep its instance rate consistent with single-instance draws starting at zero.
  - When one pass in the current submission has already staged upload slices for a promoted mesh stream, later passes with the same immutable stream reuse those upload slices until the deferred upload->static copies flush at submission end. This avoids double-staging the same mesh stream before the static buffers become bindable on the next submission.
  - When a mesh changes size, keep the old static buffers alive and draw the latest geometry from upload slices until the replacement copy completes. Pace copies across submissions for progressive updates and strict residency limits. With automatic residency, tiled exports can finish a replacement on the first tile when the same LOD would otherwise be read repeatedly from host memory.
- Line/cone/sphere/ellipsoid static promotion caches (Vulkan): these SoA pipelines split promoted state into a geometry cache and an appearance cache.
  - Keep the stream ID first in every static cache key, including mesh keys. Memory accounting and
    eviction rely on all segments and material variants of a stream being contiguous.
  - Geometry cache keys are pass-invariant and exclude `picking`, so immutable streams like axes, centers, radii, flags, and indices are shared between normal and picking passes.
  - Thin lines keep `lineStrip` in both geometry and appearance keys because the topology and synthetic index stream differ between strip and segment draws.
  - Appearance cache keys still keep `picking` and any material-layout dimension (for example `dynamicMaterial`) because those streams genuinely differ between passes.
  - Cone endpoints with identical colors share one allocation bound twice. Recheck the color
    layout on reuse, since a gradient can replace a solid color without changing the vertex count.
  - A draw-wide display color or picking ID is independent of the instance count.
    OpenGL sets the current attribute on every such draw. Vulkan repeats the value for
    the indexed proxy corners and selects a vertex-rate binding. Keep this layout distinct
    from per-instance colors in pipelines and cached draws, even at equal instance counts.
  - Spheres with dynamic material enabled and no material array use one shared default
    for the draw. Keep it independent of the renderer's material so editing SWC connectors
    leaves node highlights unchanged. Only nonempty material arrays need per-instance storage.
  - Vulkan groups sphere and screen-aligned cone quads into one indexed instance while
    retaining one record per shape. Keep the logical shape count in the stream and
    transform caches so the vertex shader can exclude unused records in the last group.
    Cached commands and indirect draws use the GPU instance count. Smooth lines and
    box cones keep one proxy per instance. Native thin lines use their original vertices.
  - Ellipsoids use one transform per instance. The center and all three axes share
    a cache revision. A size edit must update the axes for both display and picking,
    including subsequent frames that reuse the cached geometry.
  - Keep strip endpoints continuous across batches. Smooth lines interpolate endpoint
    colors for display and use the first endpoint's ID for picking. Truncating either
    color array invalidates its cache even if the next edit restores the vertex count.
  - Draws may bind mixed sources in one submission: static geometry with upload-backed appearance, upload-backed geometry with static appearance, or both static. This preserves correctness while avoiding duplicate geometry uploads during picking warmup.
  - While a static copy is pending, reuse matching upload slices across passes. If the
    data changes, draw from fresh upload slices and keep the static entry's metadata
    tied to the copy in flight.
  - Before growing a new device-local static arena segment, the backend consults the best-effort device-local heap budget and may evict cold cached `streamKey`s from the mesh/line/cone/sphere/ellipsoid static caches. Streams already touched in the current submission are protected from pressure eviction so recording does not invalidate work already bound this frame.
  - Static-arena growth failure is treated as an external resource failure. Promotion attempts fail cleanly and pipelines continue from upload-backed geometry when possible; the broker may later repromote cold streams when budget becomes available.
- Backend validates that the pipeline’s attachment formats match the currently active dynamic rendering segment; mismatches are logged at VLOG(1) and the batch is skipped.

Render-frame Identity and Performance Instrumentation

- Each rendering thread emits its own monotonically increasing identity for every engine-driven filter-pipeline evaluation,
  and Vulkan assigns every submission within that evaluation a non-zero index. The active frame token, optional
  performance start time, and submission cursor are thread-local, so ordinary rendering has no cross-thread token
  synchronization and concurrent lanes cannot overwrite one another's current-frame state. These identities are
  correctness state within a backend/compositor: each backend uses token changes to advance its local PPLL ring once per
  local frame, while monotonic asynchronous presentation and completion-safe-point matching use the exact token.
  Persistent uniform caches use a separate backend-local 64-bit generation that never repeats at a render-frame boundary.
- `Z3DPerfCollector::instance()` is thread-local, so each rendering lane aggregates and flushes its own frame/submission
  records without a cross-lane aggregation lock. Optional process-global trace and summary emission is serialized.
- Per‑submission CPU and GPU scopes are ingested and a single summary is logged at INFO once a token is safe to flush
  (typically on the next submission, after fences signal).
- Frame summaries and JSON/CSV output include submission count and synchronous fence-wait count, alongside existing CPU
  recording scopes, upload/readback byte counts, descriptor allocation, pipeline-creation counts, and unique pipeline-bind
  counts. Fence
  waits include both an explicit completion/readback boundary and a blocking frame-ring slot reuse; zero-time fence polls
  are not counted as waits. The central graphics/compute command recorder reports pipeline binds, including callers that
  pass raw handles.
- Each rendering lane snapshots its immediate transfers at frame entry and close. The `immediate` section of the frame
  log counts synchronous submissions, waits, wall time, texture copies, regions, bytes and host restores separately
  from frame submissions. The versioned JSON/CSV fields retain their existing meanings. `--v=1` also logs each
  immediate submission, including work outside a frame.
- With performance collection enabled, each completed Vulkan fill logs `VK paging` with the frame, channel,
  round and page-cache generation. `reads` counts requests to the image source, including source-cache hits.
  `host_hits` counts converted R8 bricks restored directly from the residency manager. `failed` counts pages still
  unmapped after read retries. `committed` counts newly copied bricks. Transfer totals include both metadata textures.
  `elapsed_ms` covers the entire fill. It includes `wait_ms` and can overlap asynchronous reads.
- With `--atlas_log_3d_paging_frame_stats`, `source_tile_reads` counts completed tile reads after
  `ZImgCache` misses, with optional per-round detail from `--atlas_log_3d_paging_round_stats`. Several
  bricks sharing an in-progress read count once, in the initiating request's round. Eviction can
  cause a later read. A materialized pyramid can supply pixels from memory. Use the underlying
  I/O counters to distinguish file and network reads.
- Modes (Abseil flags):
  - `--atlas_perf_mode=off|light|full` (default `light`). `off` keeps only the functional render-frame identity and skips
    collector timing, GPU timestamp queries, filter/script CPU timing, pipeline-bind accounting, and collector ingestion.
    `light` records structurally marked top-level submission/pass metrics. `full` additionally records nested GPU scopes
    inside those passes.
  - `--atlas_perf_trace=/path/to/trace.json` writes a Chrome trace file for each flushed frame (overwrites).

Vulkan export benchmark harness

- `util/benchmark/export_scene_animation_stability.py` runs scene and animation export matrices for OpenGL, Vulkan, or
  both. With no explicit input it uses both default workload sets; once `--scene` or `--animation` is supplied, only the
  supplied workload kinds run. `--extra-arg` applies to both kinds, while `--scene-extra-arg` and
  `--animation-extra-arg` configure their distinct multi-device routes. Generated commands explicitly clear scene and
  animation routing flags that were not supplied for that workload, so persisted Atlas settings cannot select an
  unrecorded device route.
- Each single-process Vulkan invocation uses `--vulkan-perf-mode=off|light|full`; `light` and `full` runs receive a unique
  run-local NDJSON path, and a successful instrumented run with missing or empty perf output is a failure.
  Vulkan animation cases also receive a run-local `--animation_worker_report_directory`. The harness validates one
  versioned report per active rendering process, the requested and actual adapter indices, and complete adjacent coverage
  of the requested frame interval. Multi-process supervisor wall time remains the end-to-end animation measurement. Such
  runs require `--child-timeout-seconds=0` because terminating the supervisor alone cannot establish that all rendering
  workers have stopped.
- Current JSON performance-summary lines identify themselves as `schema="atlas.perf.frame"`, `schema_version=1`, and must
  contain every version-1 field, including `submissions` and `fence_waits`. The harness also accepts the exact unversioned
  compatibility profile, for which both counters are unavailable rather than synthesized as zero. Unknown, partial,
  unmarked-current, or mixed record profiles fail validation.
- The harness derives the exact expected animation frame count from `Animation3D.Duration`, the requested FPS, and the
  inclusive-start/exclusive-end range. Non-zero Atlas exits, missing/zero-byte outputs, and any exact frame-count mismatch
  are retained in the aggregate and make the harness exit non-zero; remaining planned runs still execute.
- Reproducibility metadata includes Git revision/dirty state, executable SHA-256, complete top-level scene/animation
  SHA-256 values, OS/CPU/RAM, best-effort GPU/driver data, ICD environment, dimensions, FPS/range, and exact Atlas args.
  Input provenance hashes the selected top-level scene and animation files; referenced local or remote assets are not
  recursively fetched. Use `--gpu-name`/`--gpu-driver` when platform discovery is insufficient.
- Outputs include per-run manifests, `run_summary.csv`, `file_hashes.csv`, stability and aggregate JSON, and aggregate
  Markdown. Exact output hashes remain the default pass criterion. The explicit per-kind `record-only` hash policy retains
  and reports every hash variation without failing on variation alone; missing outputs or run coverage still fail.
  `--run-label` identifies a run; `--baseline-root` writes complete baseline/candidate duration and same-backend
  output-hash comparisons.
- `util/benchmark/atlas_gui_rotate_batch.py` accepts an optional `--backend` plus repeatable `--extra-atlas-arg` and records
  the exact launch command. It requires the macOS GUI capture/calibration workflow.

Descriptor & Recording Guardrails (Vulkan)

- No pool-backed descriptor-set writes while a frame is recording. Atlas treats any `vkUpdateDescriptorSets` during recording as an invariant violation (hard `CHECK`).
- `vkCmdPushDescriptorSetKHR` may be recorded only for an explicitly documented push-descriptor layout; it records command-buffer-local state and does not mutate a pool-backed descriptor set.
- Sampled-image inputs are normally bindless:
  - Shaders read from set=0 tables (`Resources/shader/vulkan/include/bindless.glslinc`) using indices passed via push constants / UBOs and `nonuniformEXT(...)`.
  - `ZVulkanDevice` owns one table for each frame-executor slot. The slot table is shared by all renderer-backend
    instances attached to that device, while its assigned indices and compatibility state remain local to that slot.
  - Bindless registration happens in the `beginRender()` pre-record phase (typically via `ZVulkanLinearScript` preRecord
    actions), after the slot's previous fence has completed. Acquiring the slot starts a registration epoch: entries used
    by the current submission are touched, while cold entries from older backend submissions may be replaced if capacity
    is needed. Record paths use lookup-only APIs, require the current epoch and image generation/view, and crash if an
    expected texture was not primed or its backing changed afterward.
  - Mutable slot access requires the executor's current `ActiveFrame` acquisition lease. The lease carries a monotonic
    serial, and its descriptor-write safe phase closes when the command buffer is first exposed for recording. Submitted,
    completed-but-not-reacquired, abandoned, and stale/reused-slot handles therefore cannot update or retire descriptors.
  - Because slot tables are shared, the recording guard is device-wide: no backend may update a bindless descriptor while
    any backend attached to that device is recording commands that can bind the table.
  - Each per-kind table directly maps canonical `ZVulkanTexture*` identity to its stable index. Canonical layout/aspect/view
    changes rewrite that index; Atlas does not retain an unused alternate-view key model. Full-table cold replacement keeps
    the epoch scan but rekeys the existing hash-map node, avoiding a capacity-plus-one allocation/rehash window.
  - Texture destruction performs one direct lookup per table kind and queues the resulting exact
    `(kind, index, address, identity)` handle for each slot that still contains it. The
    texture transfers its image views, sampler, image, and VMA allocation into a shared retirement holder instead of
    destroying them immediately. After `beginFrame()` has completed a slot's prior fence wait, the device validates all exact
    handles, replaces every still-owned descriptor with its table kind's placeholder in one batched
    `vkUpdateDescriptorSets`, and recycles those indices. A token superseded by a safe rewrite/eviction is a no-op and cannot
    retire the newer occupant. The final relevant slot releases the holder (views first, then image/allocation), so another
    in-flight slot can never reference destroyed Vulkan objects. A newer texture allocated at the same CPU address is also
    protected by its different identity.
  - Strict memory-budget recovery waits for all submitted frames and then drains every now-safe retirement queue, so
    deferred images contribute no stale VMA pressure after GPU idle. If an unsubmitted command buffer is still recording,
    it is outside the fence wait and may reference the table; the all-slot drain is deliberately deferred until its normal
    slot safe point rather than invalidating that recording.
  - Vulkan-to-OpenGL switching performs one final device-wide retirement drain after every renderer backend has switched
    and after the scratch pool has reset. Those destruction steps can queue retirements after the backends' earlier
    pre-switch drains, and no later Vulkan frame exists to consume them while OpenGL remains active. `vkDeviceWaitIdle`
    alone is insufficient because it does not consume Atlas' CPU retirement queues, replace their descriptors with
    placeholders, or release their deferred image holders. Failure to reach the final descriptor-mutation safe point is an
    engine invariant violation.
  - Shared-table capacity is a per-submission working-set contract, not a device-lifetime union of every live backend.
    When no never-used or destruction-retired index remains, registration may evict only an entry untouched in the current
    slot epoch. If every non-placeholder entry is already touched, the current submission genuinely exceeds the effective
    table capacity and Atlas fails fast with the corresponding capacity flag instead of dropping a texture.
  - Cached secondary-command-buffer validity is capability-aware. On legacy descriptor sets, any descriptor write can
    invalidate every executable command buffer that bound set 0, so mesh signatures include the slot table's set-wide
    mutation generation. With update-after-bind, descriptor rewrites leave those command buffers valid; the compatibility
    token is constant and mesh signatures rely on the stable slot set plus the numeric bindless indices already present in
    push constants. Non-DDP sphere, cone, ellipsoid, and thin-line shaders do not statically use set 0, so those draws bind
    only lighting/transforms starting at set 1 and their secondary signatures have no bindless dependency. Smooth/wide-line
    SPIR-V statically samples its line texture and therefore continues to bind set 0 even when its current specialization
    disables the textured color path. DDP peel binds set 0 and is not secondary-cached.
- Helper compute pipelines (DDP/PPLL/Block-ID compaction) must allocate + write descriptor sets in the pre-record phase; dispatch paths only bind pre-primed sets.
- Prefer explicit or immutable samplers in set layouts to avoid platform-specific sampler class issues.
- Ordinary per-frame transient and persistent pools do not use update-after-bind. Transient arenas are monotonic: allocate
  during the frame and reset once after the frame fence. Clear any retained per-frame descriptor wrappers before reset.
- When update-after-bind is selected, the only such allocation is the dedicated device-owned bindless pool.
  `ZVulkanDevice` centrally reserves and releases its exact descriptor count against
  `maxUpdateAfterBindDescriptorsInAllPools`; never duplicate that reservation per backend.
- Validation/telemetry: end‑of‑frame VLOG may include segment counts, descriptor guardrail counters, and skip reasons (format mismatches, etc.).

Pipeline Context Recorder

- Use `ZVulkanPipelineCommandRecorder` to record draw/dispatch commands with explicit state:
  - **Compute**: populate a `ZVulkanComputePassSpec` and call `recordComputePass`.
  - **Graphics**: backend owns attachments and `vkCmdBeginRendering` via `beginRenderingSegment`/`endRenderingSegment` with a `ZVulkanRenderingSegmentSpec`; pipeline contexts are draw-only and must call `recordGraphicsDraw` with a `ZVulkanGraphicsDrawSpec`.
- Debug builds enforce the contract when `--atlas_vk_enforce_pipeline_context=true`: missing viewports/scissors, incomplete descriptor coverage, absent push constants, or unexpected active queries trigger a hard `CHECK`. Disable with the flag only when debugging third-party drivers.
- `buildStaticSecondary` and `buildStaticSecondaryAsync` wrap secondary command buffer creation (render-pass continue + simultaneous use by default), making it easy to pre-record background layers on worker threads (`folly::coro` ready).
- Example – graphics pass:

```cpp
vk::raii::CommandBuffer& cb = ...; // primary command buffer (already begun)
nim::ZVulkanPipelineCommandRecorder recorder(cb);

nim::ZVulkanRenderingSegmentSpec segment{};
segment.debugLabel = "example_pass";
segment.renderArea = vk::Rect2D{{0, 0}, {width, height}};
segment.colorAttachments = {colorAttachmentInfo};
segment.depthStencilAttachment = depthAttachmentInfo;
recorder.beginRenderingSegment(segment);

nim::ZVulkanGraphicsDrawSpec draw{};
draw.pipeline = &gPipeline;
draw.pipelineLayout = &gLayout;
draw.viewports = {vk::Viewport{0.f, 0.f, float(width), float(height), 0.f, 1.f}};
draw.scissors = {vk::Rect2D{{0, 0}, {width, height}}};
draw.descriptorSets = {**frameSet};
draw.lineWidth = 1.0f;
draw.depthTestEnable = VK_TRUE;
draw.depthWriteEnable = VK_TRUE;
draw.topology = vk::PrimitiveTopology::eTriangleList;
draw.vertexBuffers = {positionBuffer};
draw.vertexOffsets = {0};
draw.indexBuffer = indexBuffer;
draw.indexType = vk::IndexType::eUint32;
draw.indexCount = indexCount;
recorder.recordGraphicsDraw(draw);

recorder.endRenderingSegment(segment);
```

- Example – compute dispatch:

```cpp
nim::ZVulkanComputePassSpec compute{};
compute.pipeline = &computePipeline;
compute.pipelineLayout = &computeLayout;
compute.descriptorSets = {**frameSet};
compute.requirePushConstants = true;
compute.pushConstantsData = &params;
compute.pushConstantsSize = sizeof(params);
compute.groupX = (workWidth + 7) / 8;
compute.groupY = (workHeight + 7) / 8;
nim::ZVulkanPipelineCommandRecorder recorder(cb);
recorder.recordComputePass(compute);
```

Vulkan Block-ID Compaction

- Raycaster candidates are grouped into append payload methods, dense-bitset readback methods, and an append-storage GPU-unique method. Hash/CAS global-set variants are deprecated.
- Vulkan raster discovery writes one ID per pixel for slices and planar cuts (R32UI) and up to four per pixel
  per attachment for volumes (RGBA32UI). Choose the reader by format even for a single attachment.
  `include/block_id_input.glslinc` reads only red from R32UI. The implicit alpha of one is a valid brick ID.
- The parallel-flush shaders share `include/block_id_workgroup.glslinc`. Each 16 × 16 group reserves one
  slot per input lane, giving 256 slots for R32UI and 1,024 for RGBA32UI. Each ID follows a fixed odd stride
  through the power-of-two table until it claims an empty slot or finds itself. No slot is reused during insertion.
  The flush therefore counts each valid ID once per group and attachment. Only the GPU-unique method deduplicates
  across groups and attachments before emitting a list. Run `ZVulkanBlockIdCompactionTest.*` in
  `zvulkantileworkerpooltest` to check collisions, duplicates, sentinels and invalid-ID reporting on a device.
- OpenGL and Vulkan choose the number of four-ID groups per ray before acquiring scratch storage.
  `--atlas_volume_rendering_progressive_blockid_effective_attachments` limits interactive refinement.
  Set it to zero to use all configured groups. Blocking captures always use the configured maximum.
  OpenGL can grow a pooled framebuffer for a capture and use just the requested outputs on
  subsequent interactive draws.
  `ZVulkanBlockIdPlan` checks dispatch and storage limits before allocation.
- The default method reserves one bit for each possible ID, including the unused zero bit, and a list
  of at most `min(maxBlockId, inputLanes)` IDs. A volume has four lanes per pixel and attachment.
  A slice or planar target has one active lane per pixel. The emit pass strides over the bitset when
  a single dispatch cannot cover it. Each lease has its own output storage and descriptors during recording.
- Raw append methods need space for every input lane. If that exceeds a device limit, volume discovery
  logs the fallback to GPU-unique compaction and skips oversized raw benchmark methods. A raw slice
  request beyond the limit reports an error before allocation. Dense readback supports volume and planar
  raycaster passes. Standalone slices use append methods.
- With GPU-unique compaction, volumes use compute discovery by default. Each output pixel traces a ray
  and marks the bitset directly. The attachment limits still control how many groups of four IDs each ray
  can request. Set `--atlas_vk_compute_blockid_discovery=false` for a raster comparison. Volume discovery
  on both APIs uses the full output grid regardless of `--atlas_blockid_rt_scale`. Slices, planar views,
  other compaction methods and compaction benchmarks keep raster discovery. Compute reports the maximum
  number of IDs any ray used in each group. Compare emitted IDs and empty groups across paths.
  A partial group can let compute [finish earlier](Atlas_Image_Paging_and_Progressive_Rendering.md).
- Methods:
  - `--atlas_vk_blockid_compaction_method=append_storage_parallel_flush_gpu_unique|append_storage_parallel_flush|append_sampled_parallel_flush|dense_bitset_readback|dense_bitset_flags_readback`
    - `append_storage_parallel_flush_gpu_unique` (default) emits unique IDs from the GPU bitset. Raster discovery first populates the bitset from the storage images. Read back only `unique_count * sizeof(uint32_t)` bytes of IDs.
    - `append_sampled_parallel_flush`: Read via `usampler2D + texelFetch`, append workgroup-local unique IDs, and flush the local table cooperatively across the workgroup.
    - `append_storage_parallel_flush`: Read via `uimage2D + imageLoad`, append workgroup-local unique IDs, and flush the local table cooperatively across the workgroup.
    - `dense_bitset_readback`: Read via `uimage2D + imageLoad`, atomically OR IDs into a dense SSBO bitset, and read back/scan that bitset on CPU.
    - `dense_bitset_flags_readback`: Same dense bitset output, but header counts are zero/non-zero flags to avoid per-ID count atomics.
  - Paged colormap slices require one of the three append methods. The two dense-bitset methods
    apply to volume and planar raycaster passes only. Use an append method for mixed scenes,
    including animation exports with separate rendering workers.
  - `--atlas_benchmark_vk_blockid_compaction=true` also dispatches the supported raycaster compaction candidates against the same block-ID attachments, validates identical output IDs, and logs separate per-method payload readback and CPU parse timings.
- Synchronization: block-ID attachments transition from color-attachment writes to the layout required by the selected compute method, then compute writes are made visible before CPU readback. Storage-image methods use `GENERAL`; sampled-image methods use `SHADER_READ_ONLY_OPTIMAL`.
- Output buffer format (SSBO header, u32 words):
  - Append payload methods: `[count][counts[8]][ids...]`
  - Dense-bitset methods: `[count_or_flags][counts[8]][bitset_words...]`
  - Append GPU-unique method: `[unique_count][counts[8]][bitset_words...][unique_ids...]`; the initial clear zeros the header and bitset. Mark writes the bitset and per-band counts. Only emit increments the unique count.
  - Payload writes are guarded by capacity, but append counters still increase for every append attempt. CPU parsing `CHECK`s counts against capacity so capacity overflow fails fast; Atlas never silently truncates block IDs.
- Descriptor/layout conventions:
  - Compaction uses the bindless layout at set 0. Direct compute discovery uses the dedicated layout described below.
  - Compaction pipelines bind their per-pass resources at set=1 (output SSBO + input buffer/storage image as needed).
  - Descriptor sets for compaction are allocated and written in the pre-record phase (via `ZVulkanLinearScript`-inserted priming actions). Record paths only bind + dispatch.

- Compute → graphics hazards are spelled out in the attachment descriptors. Example: transition a storage image written by compute into a sampled image for the lighting pass.

```cpp
nim::ZVulkanAttachmentInfo gbufferNormal{};
gbufferNormal.image = **normalsImage;
gbufferNormal.view = **normalsView;
gbufferNormal.format = normalsFormat;
gbufferNormal.initialLayout = vk::ImageLayout::eGeneral; // compute writes
gbufferNormal.finalLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
gbufferNormal.loadOp = vk::AttachmentLoadOp::eClear;
gbufferNormal.storeOp = vk::AttachmentStoreOp::eStore;
gbufferNormal.srcStage = vk::PipelineStageFlagBits2::eComputeShader;
gbufferNormal.srcAccess = vk::AccessFlagBits2::eShaderWrite;
gbufferNormal.dstStage = vk::PipelineStageFlagBits2::eFragmentShader;
gbufferNormal.dstAccess = vk::AccessFlagBits2::eShaderSampledRead;
nim::ZVulkanRenderingSegmentSpec lightingSegment{};
lightingSegment.debugLabel = "lighting";
lightingSegment.renderArea = vk::Rect2D{{0, 0}, {width, height}};
lightingSegment.colorAttachments = {gbufferNormal, colourAttachment, ...};
lightingRecorder.beginRenderingSegment(lightingSegment);

// Draw-only state (pipeline, descriptors, dynamic state) must be expressed as a ZVulkanGraphicsDrawSpec.
lightingRecorder.recordGraphicsDraw(lightingDraw);

lightingRecorder.endRenderingSegment(lightingSegment);
```

- Static background recording pattern:

```cpp
nim::ZVulkanSecondaryBuildInfo info{
  .device = &device,
  .commandPool = &secondaryPool,
  .inheritance = vk::CommandBufferInheritanceInfo{}.setRenderPass(VK_NULL_HANDLE)
};
auto staticBackground = nim::buildStaticSecondary(info, [&](vk::raii::CommandBuffer& scb) {
  nim::ZVulkanPipelineCommandRecorder secondaryRecorder(scb);
  secondaryRecorder.recordGraphicsDraw(backgroundDraw);
});

// Execute secondary draw commands inside an active dynamic-rendering segment.
nim::ZVulkanPipelineCommandRecorder primaryRecorder(primaryCmd);
primaryRecorder.beginRenderingSegment(backgroundSegment);
primaryCmd.executeCommands({*staticBackground});
primaryRecorder.endRenderingSegment(backgroundSegment);
  ```

 - Pair the recorder with back-end stats to guarantee no state leaks between passes; OpenGL-equivalent code should set the same dynamic values to ease diffing.

**Backend Segment Ownership**
- Backend/compositor exclusively owns dynamic rendering segments (attachments, clears, begin/end).
- Pipeline contexts are draw-only: they may not build attachments or call beginRendering/endRendering.
- Use `ZVulkanPipelineCommandRecorder::beginRenderingSegment/endRenderingSegment` in the backend, passing `ZVulkanRenderingSegmentSpec` with per-attachment transitions and final layouts.
- Contexts must use `ZVulkanPipelineCommandRecorder::recordGraphicsDraw` with complete state: descriptor coverage, push constants, viewports, scissors, and dynamic state as needed. The debug tracker asserts missing state in debug builds.
- Clear/load/store decisions are made at segment open; contexts must not gate clears.

**Atlas Frame → Vulkan Frame → Recording Session → Rendering Segment**
- Atlas frame: one end-to-end render request as seen by the engine/UI (“user changed a parameter, render until a stable image is ready”).
- Vulkan frame: one GPU submission slot managed by `ZVulkanFrameExecutor` (primary command buffer + fence/semaphores). A Vulkan frame may stay open across multiple passes to reduce submission overhead.
- Preferred callsite abstraction for orchestration (compositor + image filter pipelines such as raycaster/slice): `ZVulkanLinearScript` (`src/atlas/zvulkanlinearscript.h`).
  - Call sites should express logic linearly as segments + explicit CPU readback boundaries (for branching/loop control flow), without directly managing `beginVulkanFrame/endVulkanFrame` or toggling global readback wait policy.
  - The script waits for CPU readback, explicit completion boundaries and individual nodes under strict residency
    outside a submission group. Ordinary interactive presentation stays asynchronous, including the first submit.
    Frame-ring reuse can still block when all slots are in flight.
  - A bounded fence wait can wake the renderer early. The completion poll still retires slots and runs readback
    callbacks before cancellation can unwind the caller.
  - The final RGBA8 conversion and its readback share a submission. End the conversion's submission group
    before enqueuing readback so strict residency still waits at the command boundary.
  - A command node may carry a typed `SubmissionRequirement` bitset. DDP reset/count nodes request `DDPGating`, and
    captured DDP shader hooks infer the same requirement; ordinary submissions therefore skip DDP buffers, compute
    pipeline setup, and descriptor priming.
  - Call sites that need cancellation (and other exceptions) to propagate must call `script.flush(...)` explicitly; the script destructor performs a best-effort flush but must not throw and therefore swallows cancellation.
  - Guideline (conceptual): keep each script node small and single-purpose. In dynamic rendering there are no classic Vulkan "subpasses"; the closest equivalent is a rendering segment (`vkCmdBeginRendering`…`vkCmdEndRendering`) targeting one attachment set. Prefer one output surface / attachment set per `script.raster(...)` node, and split nodes when switching render targets so labels and load/store/final-use contracts remain easy to reason about.
- Recording session: one “batch collection + submit” scope inside an already-open Vulkan frame. `Z3DRendererBase::recordVulkanBatchesInActiveFrame(...)` (and the compositor helper `recordInVulkanFrame`) open a session, collect CPU batches, and call `Z3DRendererVulkanBackend::processBatches(...)` to emit commands into the active command buffer.
  - Recording-session sync point: `processBatches(...)` ends with no active dynamic rendering segment and flushes any scheduled upload→static copies (`flushScheduledCopies`). This ensures orchestration code (DDP/PPLL) can safely insert compute/copy work between sessions without accidentally recording inside `vkCmdBeginRendering`.
- Rendering segment: a single `vkCmdBeginRendering`/`vkCmdEndRendering` region inside one recording session.
  - Segment coalescing is allowed only when begin-rendering state matches: render area + the ordered attachment set + per-attachment load/store/clear + final-use contracts. Do not merge segments across incompatible pass metadata; doing so creates silent state leakage (wrong clears, wrong final layouts, or read-while-write feedback loops).
  - For a tracked attachment, the opening transition uses the texture's current layout as `oldLayout` for every load operation, including `Clear`; an untracked attachment uses its explicit `initialLayout`. The barrier covers the texture's full subresource range, while a dynamic-rendering clear affects only the bound view and render area. A newly created tracked texture uses `eUndefined` until its first transition.
  - External resource dependencies are explicit: passes must declare external image/buffer uses in `BackendPassDesc` so Vulkan can insert layout transitions and buffer memory barriers without label/payload heuristics.
- Frame-completion safe point: after the submission fence signals, the backend reaches `applyPendingArenaReset` and runs after-completion hooks. Anything that depends on “GPU really finished” (scratch reuse, descriptor arena reset, block-ID compaction parsing) must be attached to this safe point.
- When exact PPLL builds fragment lists, it uses two submissions. Count and scan finish before the CPU reads the block sums.
  Store and resolve run together. Keep frame-local reset, scan and barrier nodes with adjacent raster work
  via `commandsInSubmission`. The readback covers only block sums. Keep the compute-to-fragment barrier for
  local offsets and cleared counters, then the fragment-to-fragment barrier for stored records and counts.
  Each backend advances its PPLL resource ring exactly once when it observes a new lane-local render-frame token; tokens
  consumed by other rendering lanes do not select that backend's ring slot. PPLL parameters and buffers are reused within
  one render-frame token, so a second invocation must not prime them while the previous store/resolve is pending. The
  compositor waits before reuse by another layer or eye. Under a strict limit it also waits before releasing
  the current slot. A blocking export may keep one completed fragment buffer per backend as reclaimable
  scratch. Charge its full capacity once, even while idle. The current scan total always bounds the lists.
  Scan dispatches whose block count exceeds `maxComputeWorkGroupCount[0]` remain inside those submissions and are split
  into complete ordered chunks. A push-constant base block makes each shader chunk address its original global range, so
  large outputs are neither capped nor truncated.
- Blocking Vulkan exports check the cost of dual depth peeling and PPLL before submitting each expensive
  pass. Include live allocations and missing scratch backing. For PPLL use the completed count readback
  to size fragment storage and enforce the device's storage-buffer limit. Only a capacity refusal at a safe
  boundary can request a smaller region through `renderZ3DExportTile`. Keep the original projection and border.
  For depth peeling, allow room for the final resolve and readback. After a refusal, reuse matching
  child targets while the larger pass would still displace resident geometry.
- An untiled Vulkan view that still exceeds its strict budget can back up unrelated render targets
  to host memory after all submissions retire. Protect the current pass inputs and recheck the budget.
- A completed convergence readback lets the Vulkan compositor discard temporary peel attachments
  under memory pressure. Keep the final front color, accumulated back color and nearest depth
  resident through resolve. Count these inputs in the pass budget and restore the full slot on the
  next initialization. A queued peel group still owns all its attachments. Discard an output only
  before a complete overwrite and preserve any published image and background needed for blending.

Vulkan Entry Points (explicit)

- OpenGL entry points remain `render(...)` and `renderPicking(...)`. These drive the GL path and may begin/end GL frames as needed.
- Vulkan uses explicit, collection‑only entry points in `Z3DRendererBase`:
- Execute (may open/close the frame): `executeVulkanBatches(fn, label)`
  - Begin the Vulkan frame if none is active, set a GPU scope label, run `fn`, submit, and end the frame unless already active.
  - Record within an already‑open frame (never opens/closes): `recordVulkanBatchesInActiveFrame(fn, label)`
    - Asserts an active frame (`beginVulkanFrame()` must have been called by the owner) and performs the same session invariants and submission.
  - Enqueue only: `renderVulkan(eye, ...)` / `renderPickingVulkan(eye, ...)`
- Enqueue backend‑neutral batches only. These assert Vulkan backend.
  - Aggregators may call `renderVulkan`/`renderPickingVulkan` on source renderers outside an active recording
    session to collect CPU batches only; submission (begin/end frame and emit) must be done by the owning renderer
    via `executeVulkanBatches` or `recordVulkanBatchesInActiveFrame`.
- Invariants:
- For Vulkan, call `renderVulkan`/`renderPickingVulkan` inside an execute/record block when emitting from the same
  renderer that will submit. Aggregation workflows can collect from other renderers out of session and then append
  those batches to the submitting renderer.
  - A valid active surface must be set before the first append in a recording session, or the first batch must carry attachments explicitly. Violations cause a CHECK and include the pass label.

Pass setup patterns (setActiveSurfaceWithLoadStore):
- Clear + write: `renderer.setActiveSurfaceWithLoadStore(surfaceOrLease, LoadOp::Clear, StoreOp::Store, LoadOp::Clear, StoreOp::Store, clear)`
- Overlay (preserve color, reset depth): `renderer.setActiveSurfaceWithLoadStore(surfaceOrLease, LoadOp::Load, StoreOp::Store, LoadOp::Clear, StoreOp::Store, clear)`
- Preserve per‑attachment policy (DDP/WA/WB surfaces): `renderer.setActiveSurfaceWithLoadStore(surfaceOrLease, Preserve)`

Example (pseudocode)

```
// Simple: execute (may open/close frame for you)
renderer.setCollectOnly(true);
// Clear+Store both color and depth at pass start
renderer.setActiveSurfaceWithLoadStore(lease, LoadOp::Clear, StoreOp::Store, LoadOp::Clear, StoreOp::Store, {});
renderer.executeVulkanBatches([&]{
  renderer.renderVulkan(eye, myRenderer);
}, "my_pass");
renderer.setCollectOnly(false);

// Advanced: owner controls the frame lifetime once
renderer.beginVulkanFrame();
auto guard = folly::makeGuard([&]{ renderer.endVulkanFrame(); });
renderer.setCollectOnly(true);
// Preserve per-attachment load/store on surfaces that encode policy (e.g., OIT)
renderer.setActiveSurfaceWithLoadStore(lease, Preserve);
renderer.recordVulkanBatchesInActiveFrame([&]{
  renderer.renderVulkan(eye, myRenderer);
}, "my_pass");
renderer.setCollectOnly(false);
```

Vulkan Descriptor Set/Binding Map

- See `src/atlas/zvulkanbindings.h` for canonical binding numbers.
  - Atlas uses a shared set ordering across Vulkan graphics pipelines when feasible:
  - Set 0 — Bindless sampled images (`Resources/shader/vulkan/include/bindless.glslinc`):
    - binding 0: `texture2D atlas_bindlessTexture2D[]` (sampled images)
    - binding 1: `texture2DArray atlas_bindlessTexture2DArray[]` (sampled images)
    - binding 2: `texture3D atlas_bindlessTexture3D[]` (sampled images)
    - binding 3: `utexture2D atlas_bindlessUTexture2D[]` (sampled images; compute-only visibility today)
    - binding 4: `utexture3D atlas_bindlessUTexture3D[]` (sampled images)
    - binding 5: immutable sampler `atlas_samplerLinearClamp`
    - binding 6: immutable sampler `atlas_samplerNearestClamp`
    - binding 7: immutable sampler `atlas_samplerLinearBorderZero3D`
    - Index 0 in every table is reserved for a placeholder texture ("no texture").
    - Shaders should use the helper macros (e.g., `atlas_bindlessSampler2DLinear(idx)`) instead of directly spelling sampler constructors.
  - Set 1 — Lighting UBO (std140, dynamic):
    - binding 0: `vk::DescriptorType::eUniformBufferDynamic` slice (vertex + fragment).
    - Shader: `Resources/shader/vulkan/include/lighting.glslinc`
  - Set 2 — Transforms/Material UBOs (std140, dynamic):
    - binding 0: frame transforms dynamic slice (per-eye)
    - binding 1: object transforms dynamic slice
    - binding 2: material UBO dynamic slice
    - Shader: `Resources/shader/vulkan/include/matrices_material.glslinc`
  - Set 3 — OIT buffers (storage; exact PPLL + DDP flag):
    - binding 0: PPLL params SSBO
    - binding 1: DDP "changed" flag SSBO
    - binding 2: PPLL counts SSBO, reused for store attempts after the scan
    - binding 3: PPLL offsets SSBO
    - binding 4: PPLL fragments SSBO

- Passing sampled inputs:
  - Shaders normally receive bindless indices via push constants or small UBOs; sampling uses `nonuniformEXT(index)`.
    The PPLL list resolve uses its direct opaque-depth push binding when the logical device supports it.
  - Registration and index assignment happens in the beginRender pre-record phase (typically via `ZVulkanLinearScript`).
  - `ZVulkanDevice` owns one bindless descriptor set per frame-executor slot (keyed by `activeFrameKey()`) and allocates all
    of them from its dedicated bindless pool. All renderer backends on the device share the current slot's set. The set
    handle stays stable for cached command buffers and may be mutated only after that slot's previous submission completes
    and before any backend begins command-buffer recording.
  - Indices are slot-local; the same texture may have a different index in another slot. Each acquired slot begins a new
    registration epoch, and recording-time lookup accepts only entries touched for that submission. Legacy tables expose a
    set-wide mutation generation for command-buffer compatibility. Update-after-bind tables expose a constant compatibility
    token because current descriptor contents do not invalidate executable command buffers.
- Required device features (Vulkan 1.3; enabled in `ZVulkanContext`): `descriptorIndexing`, `runtimeDescriptorArray`, `shaderSampledImageArrayNonUniformIndexing`, `descriptorBindingPartiallyBound`. (`descriptorBindingVariableDescriptorCount` is optional; Atlas sizes bindless tables explicitly.) `VK_KHR_push_descriptor` is also optional and does not affect device compatibility.
- Direct volume block-ID discovery uses a separate compute layout. Set 0 binds only the previous ray depth, page
  directory, page table and entry/exit array as samplerless images. Analytic rays use a placeholder array. Sets 1 and 2
  reuse the ray and paging uniforms. Set 3 binds the output buffer. This keeps the graphics bindless tables unchanged.

Bindless capacity flags (requested; clamped to device limits):
- `--atlas_vk_bindless_texture2d_capacity`
- `--atlas_vk_bindless_texture2darray_capacity`
- `--atlas_vk_bindless_texture3d_capacity`
- `--atlas_vk_bindless_utexture2d_capacity`
- `--atlas_vk_bindless_utexture3d_capacity`

Policy:
- These flags specify the *requested* per-submission bindless descriptor table capacities for set=0 sampled images. Shared
  device tables retain cold entries as a cache, but can recycle an entry not touched by the current registration epoch.
- Atlas computes an *effective* capacity policy once per Vulkan logical device creation:
  - Physical-device evaluation applies the per-stage and pipeline limits from `VkPhysicalDeviceLimits` or
    `VkPhysicalDeviceDescriptorIndexingProperties` and accounts for the shared pool budget.
    When layer merges push depth in set 1, Atlas reserves one sampled image against the fragment and pipeline
    limits. The compute stage, set 0 and its pool retain their full budgets.
  - The five sampled-image arrays and three immutable samplers share a single set. Layouts with at most
    `VkPhysicalDeviceMaintenance3Properties::maxPerSetDescriptors` descriptors are guaranteed to fit. For a larger
    candidate, the logical device checks the exact bindings, flags and samplers with
    [vkGetDescriptorSetLayoutSupport](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetDescriptorSetLayoutSupport.html).
    A positive result preserves all five capacities. On rejection, Atlas reserves the three sampler slots and fits
    the arrays into the remaining guaranteed space using the same table priorities. The layout, per-slot tables,
    pool reservation and startup log all use the selected device's final capacities.
  - If `descriptorBindingSampledImageUpdateAfterBind` is enabled, Atlas creates only the dedicated bindless set/layout/pool
    with update-after-bind enabled. The device-level reservation is exact:
    `frameSlotCount * (sum(effective sampled-image table capacities) + 3 immutable sampler descriptors)`.
    Fixed UBO, SSBO, and storage-image capacity from ordinary backend pools is not charged to the update-after-bind budget.
  - `ZVulkanDevice` owns the reservation counter, validates pool creation against
    `maxUpdateAfterBindDescriptorsInAllPools`, and releases the reservation only after the bindless pool is destroyed.
    Backend instance count therefore cannot multiply or bypass the device-global limit.
  - Atlas logs the requested and effective capacities at INFO, including the limiting constraint when a device
    requires a smaller table.
  - If the device cannot satisfy the minimum bindless contract (at least 1 entry in each table so index 0 can be the
    reserved placeholder), Atlas fails fast during Vulkan device creation with a clear error.
- Effective capacities are treated as immutable for the device lifetime because pipeline layouts depend on them. To
  apply new requested values, restart Atlas. Runtime physical-device switching is intentionally unsupported because every
  backend, scratch resource, descriptor table, and VMA allocation belongs to the existing logical-device lifetime.

Guidelines
- Allocate frame‑scoped descriptor sets from the backend arena; avoid per‑context pools.
- Do not write pool-backed descriptor sets during recording; update UBO contents only.
- Use bindless indices (push constants/UBOs) for volatile sampled-image inputs unless an explicitly documented push-descriptor layout applies; register sampled resources in the pre-record phase.
- Keep this set ordering consistent across contexts.

Invalidation & Progressive Rendering

- A `Z3DFilter` tracks invalidation bits (mono/left/right). When a bit is set, the engine knows that eye needs processing.
- Causes of invalidation:
  - Parameter changes (wired in `Z3DFilter::addParameter`)
  - Global camera/viewport changes and engine output-size changes
  - Per-filter `updateSize(targetSize)` calls (size handling, then invalidates all results)
- Image filters request cancellation on invalidate and defer renderer resets to the next `process()` to avoid mutating state mid-pass.
- A render attempt that throws does not inherit completion from the preceding frame: the engine resets its internal progress to a non-complete value, reports the rendering error, and does not emit benchmark completion markers for that attempt. The UI still receives its terminal progress-indicator value so an error does not leave the progress controls open.

Debug reason plumbing (debug builds only)

- `Z3DFilter` exposes `debugSetInvalidateReason` and `debugTakeInvalidateReason` (no-ops in release).
- `addParameter` tags a human-readable reason with a JSON snapshot.
- `Z3DImgFilter::invalidate` prints reasons (with `inv` and current `m_state`) and suppresses duplicate messages for the same state.
- For analysis only, `Z3DImgFilter` also skips global-cut invalidations that don’t change the effective cut against the image AABB (epsilon-based).

Canvas and Lifecycle

- `Z3DCanvas` posts UI events to the canonical engine. Direct presentation updates on `renderingFinished`; regional
  presentation uses participant completion notifications.
- The UI thread owns every `QGraphicsPixmapItem` mutation. Direct presentation uses the existing full-frame pixmap.
  Fixed-region Vulkan presentation uses one persistent pixmap item per observed region index, overlaid on the latest direct
  pixmap so regions without a current result retain a full-frame underlay.
- Direct and regional presentation copy the valid pixels into canvas-owned storage under the source engine's
  target-switch mutex. The renderer may reuse the readback buffer as soon as the copy finishes. Backend switches
  clear pending frame readiness under the same lock before retiring the old buffers.
- The UI thread creates and installs the pixmap after unlocking. Reuse only unshared storage and overwrite every
  pixel, including transparent ones. Keep replacement within one UI event so a paint cannot see a cleared item.
- A regional completion notification carries an attached presentation source, region index, and fixed-region geometry.
  Different regions may temporarily show different sizes, progressive levels, or successive render states. Before resize,
  stereo, capture, or another nonregional operation reuses those source buffers with different geometry, the rendering
  thread retires the current presentation attachment. Queued old notifications drop, an in-progress conversion completes,
  and subsequent notifications use a new attachment; normal regional steps do not rotate the attachment.
- Canvas geometry and device-pixel ratio are sampled on the UI thread and passed by value to the rendering thread. Resize
  or a device-pixel-ratio change leaves the last regional pixmaps visible and invalidates regional query availability. Each
  region is replaced when its next result arrives; a result completed before resize may temporarily retain its old size.
  Engine attachment and detachment queue canvas updates and track the canvas through a `QPointer`.
- Because render loops no longer pump the render thread's Qt event queue mid-frame, queued canvas/input events now apply after the active render unwinds unless the entry point explicitly cancels first.
- Route drags, wheel events, trackball navigation keys and resize through the same motion cancellation
  policy. Smooth navigation gives a moving preview a bounded chance to finish, even during key repeat.
  Context menus, double-clicks, captures, SWC mode changes and camera actions from the toolbar or
  Camera Control request cancellation before queueing work. Pass rotation angles and selected object
  IDs by value. Resolve bounds and mutate the camera on the canonical rendering thread.
  Camera input leaves an explicit capture intact. Apply the queued camera change after capture.
- Teardown (ordering and guards):
  - Queued signals can arrive after detaching/destroying engine.
  - `Z3DCanvas::renderingFinished` guards its engine pointer before access.
  - Engine destructor sets a shutdown flag (`m_shuttingDown`) so `event()` ignores late posts.
  - Pool release closes the regional-delivery lifetime gate before deleting worker engines. Queued callbacks observe the
    disabled gate, while an in-progress buffer conversion holds the gate lock until its canvas copy completes. Backend
    switching releases the pool before acquiring the canonical target-switch mutex, preserving the gate-then-target order.
  - `detachCanvas()` disconnects engine/canvas signals, clears the engine-side canvas pointer, and queues regional
    presentation disablement plus canvas-side engine detachment. Engine teardown then releases the worker pool before the
    canonical rendering resources and adjusts `devicePixelRatio` without waking the canvas.
  - Watcher lifetime: engine tracks observed `ZWidgetsGroup*` in `m_observedWGs` and erases on `destroyed`. The set is declared before the compositor so it outlives the groups during destruction.

Logging

- Uses Abseil logging: `LOG`, `VLOG`, and `CHECK`.
- Atlas file logs flush every write by default for debugging parity during the glog-to-Abseil migration. Setting
  `--atlas_log_always_flush_files=false` buffers INFO/VLOG file writes and flushes on WARNING or higher, after 1 MB of
  buffered file output, after 30 seconds on the next log write, on explicit `absl::FlushLogSinks()`, and during logging
  shutdown. Console output still flushes immediately.
- Notable info logs:
  - “3D animation parameters bound” — first animation binding completed.
  - In debug builds (`ATLAS_DEBUG_VERSION`), you’ll also see: “image filter invalidate: …” with parameter/global reasons and state bits.
- Vulkan logging hygiene:
  - No-op sampled-read transitions are suppressed: `ensureSampledReadable` only logs when a layout change occurs.
  - Dynamic rendering ‘begin’ logs always carry a non-empty label; empty pass labels fall back to `<unnamed>`.
  - `TextureCopy` OIT UBO priming (`set=3,binding=0`) logs at most once per frame per pipeline context.
  - Upload arena capacity changes are logged; steady-state per-call capacity is not repeated.

Level Semantics (Vulkan)
- info (one line per submission/pass): CPU time, GPU total time, followed by per-scope GPU timings and concise counters appended at the end.
  - Example: `VK batches [frame#F sub#S] 'pass' CPU 1.234 ms GPU 0.987 ms | scopeA 0.456 ms | scopeB 0.531 ms | dsets=… ovsets=… pipes+=… bound=… segs=… clr=… ld=… dwr=… rew=… upload_hi=…B static=…B rb=…B rbinflight=…`
- vlog(1): lifecycle and decisions, but no per-draw spam.
  - Begin: `recordVulkanBatchesInActiveFrame('label') activeSurface colors=N depth=bool`.
  - End (aggregated): `pass_end pass='label' cpu=… ms draws=… segs=… clr=… ld=… dsets=… ovsets=… pipes_bound_delta=… dwr=… rew=… uploads_delta=…B static_delta=…B rb_delta=…B rbinflight_delta=… transitions=… noop=…`.
- vlog(2): deep internals (per-draw, per-descriptor, per-layout, allocations). Prefer gating behind `VLOG_IS_ON(2)` and skip unchanged/no-op cases.

Renderer Base surface logs (vlog(1))
- When the renderer sets or preserves the active surface, a short line is emitted with counts and load/store policies.
  - `activeSurface set: colors=N depth=bool colorLoad=Load colorStore=Store depthLoad=Clear depthStore=Store`
  - `activeSurface preserved: colors=N depth=bool`

Runtime Flags and Config Flagfile

- Atlas normally reads `user_settings_flagfile.txt` in the user config directory at startup.
  An explicit `--atlas_run_paged_sampling_probe` or `--atlas_diagnostic_log` skips this saved flagfile
  so local settings cannot change the diagnostic run. Supply these flags on the command line.
- Atlas now generates and edits that file through the UI instead of shipping a static template:
  - Edit → Settings... opens the structured editor for the curated user-facing flag subset.
    On macOS, the action uses Qt's preferences role and may be moved into the standard application menu.
  - The dialog includes **Save and Restart**, which saves the flagfile and then goes through the app-wide restart path.
  - The dialog itself exposes **Edit Config Flag File...** to open the same `user_settings_flagfile.txt` in an external editor.
  - The dialog also exposes **Open Config Folder** for manual inspection or backup.
- The structured editor remains a thin layer over the flagfile. Persistence still lives entirely in `user_settings_flagfile.txt`; there is no second config store for these settings.
- The dialog is backed by three pieces:
  - `src/atlas/zflagsettingsregistry.cpp` defines the curated GUI-visible subset of flags, category ordering, and editor choices.
  - `src/atlas/zflagfiledocument.cpp` loads the current flagfile, tracks duplicate managed flags, preserves the manual block, and writes the normalized managed section back atomically.
  - `src/atlas/zflagsettingsdialog.cpp` builds the GUI. It uses `ZBoolParameter` and `ZStringParameter` for ordinary checkbox/text fields, and custom combo boxes for finite-choice flags so invalid saved values can still be surfaced to the user instead of silently normalized.
- File format is standard Abseil flagfile syntax:
  - One flag per line, `--name=value`.
  - `#` begins a comment; blank lines are allowed.
  - Booleans use `true/false`; numeric flags use integers or decimals as appropriate.
  - String-list flags use Abseil's comma-separated format; optional string/path flags use an empty value for `std::nullopt`.
  - Finite-choice flags use typed Abseil enum parsers with canonical lowercase values. Parsing is ASCII case-insensitive, and values are written back in canonical lowercase form. Invalid values fail during flag parsing instead of being normalized later in the call site.
- Atlas Settings rewrites the managed section on save and preserves the dedicated manual block for custom flags that are not exposed in the dialog. Users who edit the file directly should place non-GUI flags in that preserved block.
- Apply on restart: changes take effect the next time Atlas starts. Advise users to check startup logs for any flag parse errors.

Adding or updating flags for users

- Prefer exposing options that are safe to tweak without recompiling: performance limits, memory sizing, debug toggles, rendering heuristics that don’t alter file formats or scene serialization.
- When you add a new Abseil flag intended for users:
  - Define the flag in code with a sensible default and a clear description.
  - For enum-like string choices, prefer a small enum plus the shared table-driven Abseil parse/unparse helper in `src/img/zabslflagtypes.h`. Keep the enum name consistent with local conventions; new enum types should not start with `Z` unless they are part of an existing `Z*` API family.
  - Add a curated entry to `src/atlas/zflagsettingsregistry.cpp` with a clear label, category, and editor type. The GUI uses Abseil flag reflection for compiled defaults and descriptions, so do not duplicate those values elsewhere.
  - Keep naming consistent with existing prefixes: `atlas_*` for app/platform/runtime behavior, `zimg_*` for image/FFT stack, `atlas_debug_vulkan` for Vulkan.
  - Group related flags and avoid leaking internal or unsafe toggles (e.g., experimental invariants, crash-on-warning). If a flag is debug-only, make that clear in its comment.
  - Update documentation: briefly mention new user-togglable flags in `docs/USER_GUIDE.md` (configuration section) if they are likely useful to end users.
- Do not introduce telemetry or logging that could leak user data. Follow the security/privacy guidance in AGENTS.md.

Common examples in the generated settings file / dialog

- `--atlas_image_cache_memory_proportion` and `--atlas_image_region_cache_memory_proportion` control
  the [image cache limits](USER_GUIDE.md#image-cache-memory) for source tiles and assembled regions, respectively.
- `--atlas_debug_opengl` / `--atlas_debug_vulkan` — enable GL/Vulkan debugging aids.
- `--atlas_default_render_backend` — choose the default 3D renderer backend at startup (`opengl` or `vulkan`).
  Report recoverable Vulkan startup failures through `renderingWarning`. A `renderingError` cancels an export.
  Exports that depend on a Vulkan adapter or worker report must reject fallback before rendering.
- `--atlas_volume_rendering_maximum_round` sets the paging limit per visible volume channel and eye (default 100).
- `--atlas_log_always_flush_files` — keep file logs immediately flushed for debugging, or disable for lower log overhead.
- `--v` — set global log verbosity.

Render Batch Contract

- Neutral batches: renderers enqueue backend‑neutral `RenderBatch` structs that describe state, bindings, and geometry.
- Viewport is authoritative: `BackendPassDesc::viewport` is the single source of truth for render area and depth range.
- Attachments and images:
  - Framebuffer attachments are passed via `AttachmentHandle` (backend + opaque id).
  - Sampled images are passed via `SampledImageHandle` (backend + opaque id) or CPU pixels where explicitly supported (e.g., fonts).
- No GL pointers in payloads: payloads no longer carry `Z3DTexture*`. GL renderers still use GL textures internally for the OpenGL path, but Vulkan paths consume only handles.

Debug/Release Builds

- Define `ATLAS_DEBUG_VERSION` at compile time to enable extra diagnostics for invalidation attribution.
- Run with `--v=1` to see `VLOG` output.

Adding a New 3D Object View

1) Create a `Z3DObjView` subclass (e.g., `Z3DNewTypeView`) for your document type; implement `hasObj`, `boundBoxOfObj`, `read/write(view JSON)`, and `viewSettingWidgetsGroupOf`.
2) Instantiate it in `Z3DRenderingEngine::init()` (or similar factory) and connect its signals to engine (`objViewReady`).
3) Ensure the view registers its filters with the engine (via `Z3DFilterView::filters()`/`updatePipeline()`), so the compositor sees them in its geometry/volume lists.
4) Ensure the view respects visibility/selection and updates the engine bound box.
5) Extend scene (de)serialization in the view for per-object 3D JSON.

Coding Guidelines

- Follow existing style (Qt, modern C++20).
- Keep UI and engine responsibilities separated; prefer posted calls over shared state.
- Prefer plain data transfer (ids, JSON, POD) across threads.
- When in doubt about a cross-thread call, add a `thread()` equality check and use `invokeMethod` accordingly.

Testing and Diagnostics

- Prefer small, focused tests for views/components (where available).
- Use verbose logging (`--v=1`) to trace rendering progress and apply order.
- For headless animation export, the default tile settings are `--output_tile_size=1080 --output_tile_border=64`.
  Use `--output_tile_size=512 --output_tile_border=64` for huge out-of-core or low-VRAM exports where smaller
  tiles improve temporal page-cache reuse across frames.
Image Rendering Pipeline
Invariant Checks and GL Parity (Vulkan)

- Principle: Vulkan paths should match OpenGL renderer behavior for benign skips, and crash fast on invariants that “should never happen”. This helps surface pipeline issues early and keeps parity with long‑standing GL semantics.
- GL‑parity early returns (no crash):
  - Empty payloads (no geometry, no image, zero vertices/indices).
  - Picking passes without picking colors when GL also skips (e.g., fonts, lines, spheres, cones, ellipsoids).
  - Transient/paged resources not yet ready (e.g., paged volume textures) where GL progressively renders — Vulkan skips that draw safely.
- Invariant failures (CHECK crash):
  - Null `renderer` in non‑empty payloads.
  - Size mismatches between parallel arrays (positions/texcoords/colors/pickingColors, etc.).
  - Required descriptor set layouts/descriptor sets/buffers fail to allocate or are missing at record time.
  - Resolve/composite format contracts (e.g., WA/WB resolves require exactly one color attachment and no depth).
- Debug‑only guards (DCHECK):
  - Index ranges derived from CPU tensors.
  - Sanity assertions inside hot loops that are too expensive for release.

Notes
- OOM or external resource exhaustion may trip CHECKs: we treat these as fatal in Vulkan paths to avoid silent rendering fallthrough. If a path is expected to be optional/transient, prefer a guarded early return and document the GL parity.
- Pool-backed descriptor-set writes during recording are treated as invariant violations (CHECK). Per-draw resource variation uses dynamic offsets, bindless indices, or an explicitly documented push-descriptor layout.

- Overview
  - 3D images are rendered via `Z3DImgFilter`, which hosts two renderer paths:
    - `Z3DImgRaycasterRenderer` for volumes and 2D images (depth==1) with transfer functions.
    - `Z3DImgSliceRenderer` for explicit plane slices with colormaps.
  - The filter outputs multiple renderings (`Image`, `OpaqueImage`, stereo variants) consumed by the compositor.
  - Internally, the compositor consumes image filters via engine-managed `Z3DImgFilter*` lists.
  - When `Z3DImgFilter::setData()` detaches an image, disconnect the previous pack's two subregion
    signals and context menu connection by their exact handles. The pack can outlive this attachment
    and other subscriptions must survive. Qt can still deliver calls queued before disconnection.
  - Vulkan orchestration: `Z3DImgFilter::process()` builds a per-eye `ZVulkanLinearScript`, then delegates node population to the image renderers (`Z3DImgRaycasterRenderer::recordVulkanStagesToScript`, `Z3DImgSliceRenderer::recordVulkanStagesToScript`) with the filter optionally inserting a bound-box overlay node. Each `script.raster(...)` node captures one logical pass / attachment set, so the backend can optimize/coalesce submissions later without touching filter call sites. When the same filter renders both raycaster/overlay and slice outputs, keep a submission safe point between those independent outputs so the residency broker can swap cold scratch/cache resources before preparing the next output.

- Fast vs Full-Resolution
  - On load, Atlas first decides whether the source fits GPU-resident rendering by calling `Z3DGpuInfo::getDataScaleForTexture(...)`.
    `Z3DImg::isVolumeDownsampled()` reflects that GPU-fit decision only.
  - Preview dimensions are independent of the paging decision. Finish cancellable preview
    work before publishing display ranges. A cancelled edit must leave the previous ranges,
    channel images and page mappings consistent. See [image paging](Atlas_Image_Paging_and_Progressive_Rendering.md).
  - The UI toggle “Full Resolution Rendering” switches the filter/renderer into a progressive mode that:
    1) Renders a fast result first (downsampled path) for instant feedback.
    2) Iteratively fills a GPU cache of full-res blocks and accumulates a refined image across rounds per channel.
  - Progressive state and cache uploads are cancellation-aware through `Z3DGlobalParameters::cancellationSource`.
  - Full-resolution captures must resolve paged slices before publishing a frame. See
    [slice paging and export retries](Atlas_Image_Paging_and_Progressive_Rendering.md).

- Ray setup and optional entry/exit textures
  - The default fragment shader intersects each ray with the volume as described in **Volume Ray Setup**.
  - With analytic rays disabled, `Z3DImgRaycasterRenderer::prepareEntryExit()` renders the front and back faces of the clipped volume with `Z3DTextureAndEyeCoordinateRenderer` into a two-layer texture (entry at layer 0, exit at layer 1).
  - That entry/exit texture is sampled by `image3d_raycaster*.frag` to integrate along the ray per pixel.
  - To reduce GL object churn, temporary FBOs/textures are leased from `Z3DScratchResourcePool`.
  - Important: we retain the entry/exit lease until the next `prepareEntryExit()` call; see “Alias correctness” below.

- Block-ID pass and Full-Res Cache
  - When full-res is active (`!fast && isVolumeDownsampled()`), the renderer:
    - Discovers the bricks needed along unfinished rays. OpenGL collects per-pixel IDs on the CPU.
      Vulkan normally returns a compact list from the GPU.
    - Passes the IDs to `Z3DImg::updateAndUploadPageDirectoryCaches()` to load missing bricks.
    - Renders each channel into a layer array. The shared Vulkan compositor merges every populated
      layer. Use the visible channel count for volumes and the full channel count for slices.
      Both the bindless and depth-push variants use the same merge logic.
  - Both backends use the [source maximum](Atlas_Image_Paging_and_Progressive_Rendering.md) to skip
    empty image blocks. Reuse it across display ranges only for the same source and pyramid.
    Clear local maxima when replacing the source.
  - The renderer owns [first-round requests](Atlas_Image_Paging_and_Progressive_Rendering.md)
    per eye. Include any new input to analytic discovery in the reuse check. Vulkan still fills
    each channel at the submission completion safe point when it skips dispatch and readback.
  - In later rounds, both volume collectors apply `volume_refinement::prioritizeBlockIds` to the sorted requests.
    When the request count exceeds twice the number of image slots, alternating between the two ends can leave
    a paused ray waiting forever for a middle ID. Subsequent rounds start one cache capacity farther through the
    ascending IDs, wrapping at the end. The fill reserves space for requests awaiting page-table allocation and
    checks completion against the full request count. Round zero, planar rendering and slices keep their original order.
  - A local cut whose lower and upper bounds are equal is a planar slice, not a volume raycast. OpenGL handles that case through `render2DSliceOf3DImage()`: fast preview first, then a slice-shaped block-ID pass and a paged transfer-function slice draw. Vulkan mirrors that behavior with explicit planar progressive stages; the volumetric progressive raycaster stages remain volume-only and should continue to `CHECK` if planar geometry reaches them.
  - `Z3DImg` owns:
    - Page directory and page table cache textures (3D integer textures) per channel.
    - The image block cache texture per channel (3D texture storing block bricks).
    - Mapping logic (`m_levelScales`, `m_posToBlockIDs`, `m_maxPagedBlockID`, `m_pageTableBlockSize`, etc.).
    - The configured `--atlas_image_block_size` is a starting point. `Z3DImg::setScale()` preserves it when the exact
      paging layout fits the 32-bit block-ID domain; otherwise it retries larger supported brick sizes in order and logs
      the promotion. This keeps normal datasets unchanged while allowing huge rectangular/anisotropic sources to remain
      fully addressable without truncating data.
  - OpenGL block-ID readback compaction uses `Z3DBlockIdCollector`. Candidate implementations live as small state types in `z3dblockidcollector.cpp`; each one has the same shape: construct/reset with the max block ID, `addBuffer()` for each downloaded readback buffer, then emit sorted IDs in the requested order. The current production state alias points to the dense bitset path: block IDs are dense and one-based, so it records IDs in per-thread bitsets, ORs those bitsets into persistent state after each buffer, and scans the final bitset directly in the renderer-required order.
  - `Z3DImg::maxPagedBlockID()` returns the stored max block ID generated with the paging hierarchy. Keep it updated at the same time as `m_posToBlockIDs`; do not recompute it later from derived page-table arrays.
  - To compare real scene inputs, run Atlas with `--atlas_benchmark_blockid_collectors` and optionally set `--atlas_benchmark_blockid_collectors_runs=N`. The OpenGL block-ID paths then replay the same downloaded buffers through the production-default state, dense bitset, current TBB concurrent set, filtered TBB concurrent set, Boost concurrent flat set, thread-local vector/sort, thread-local Abseil/Folly hash-set merge, and sequential integer-sort states, validate identical results, and log sorted end-to-end timings for each render pass. With the flag off, replay buffers are not copied.
  - Synthetic CPU-only collector timing lives in `zbenchmark`. Use a filter such as `--benchmark_filter=BlockIdCollector` to run the generated 1024x1024 RGBA32UI-equivalent stress cases plus real-log-shaped sparse readback cases without adding benchmark noise to normal `ctest` runs.
  - Vulkan raycaster block-ID compaction is selected with `--atlas_vk_blockid_compaction_method`. The current production default is `append_storage_parallel_flush_gpu_unique`; benchmark candidates include `append_sampled_parallel_flush`, `append_storage_parallel_flush`, `append_storage_parallel_flush_gpu_unique`, `dense_bitset_readback`, and `dense_bitset_flags_readback`. Run with `--atlas_benchmark_vk_blockid_compaction` to record those candidates against the same real attachments, validate identical compacted IDs, and log GPU time, payload readback time, payload size, and CPU parse time per method.
  - Vulkan raycaster and slice compaction read the small headers at the frame-completion boundary, then read each
    non-empty exact ID/bitset payload needed by that result. Capacity mismatches remain hard failures; payloads are never
    truncated.
  - Keep the first interactive preview independent. Each Vulkan refinement step pairs one channel's block-ID
    discovery and its draw in the same image-filter evaluation. End discovery at the cache fill, then check
    cancellation. Draw overlays and merge layers only when a pass produces pixels. Protect the source
    channel's resident R8 cache through draw preparation and submission, where the usual
    fence pins take over. Returning to the compositor between those passes can evict the just-filled cache,
    invalidate the page mappings and repeat discovery without ever sampling the new bricks. Release protection
    on every exit and keep checking the page-cache generation before declaring the channel complete.
  - Paged images publish metadata on demand. Texture accessors restore missing or invalidated textures.
    After a change, both backends publish the full page directory. OpenGL also uploads the full page table.
    Vulkan can update the previous table in place. Both skip publication when the generation is unchanged.
  - `Z3DImg` owns the canonical CPU page-directory/page-table state and exposes a per-channel page-cache generation. Vulkan image renderers share the backend-owned `ZVulkanPagedImageBlockUploader`, so raycaster and slice paths sample the same page-directory/page-table/image-cache texture owner for a backend. The uploader records the generation uploaded into its metadata textures and refreshes when the shared CPU generation changes, preserving the no-op upload fast path without allowing stale metadata after cache resets or future uploader recreation.

  - On creation and after eviction, transition the Vulkan R8 cache to shader-read layout even if
    discovery returns only empty pages. Leave unused slots unwritten. A shader may sample a slot only
    through a valid mapping, published after uploading the entire brick including its halo. Eviction
    invalidates mappings for the current GPU allocation. Host shadows can outlive that allocation.
  - Vulkan fills matching host shadows first. `ZVulkanResidencyManager::findPagedImageCacheBlockShadow`
    checks the display range, source scale and padded extent under the residency lock. It returns a shared
    handle to the converted R8 brick. Each ready batch holds the immutable pixels until they are copied
    into staging, even if the shadow is replaced. A failed lookup
    requires a source request. CPU workers read remaining bricks in parallel while the render thread
    consumes the ready prefix in request order. This preserves LRU assignment across different worker schedules.
    Round `--atlas_vk_paging_upload_batch_bytes` down to whole padded bricks with a minimum of one.
    A fill pins the R8 image and keeps at most one transfer pending. Pack the next batch into a
    disjoint range if it already fits in staging. Wait before reusing a busy range, resizing the
    buffer or submitting the next copy. Drain the final copy before publishing metadata or leaving
    the fill, including cancellation. Within each submission, sort disjoint destinations to combine
    adjacent X slots in the same row and slice. Slot reuse starts a new submission.
  - Vulkan limits concurrent local brick reads to the CPU pool width. Each brick can still read tiles in
    parallel. Cancellation wakes the uploader immediately. Join all readers before releasing the queue and
    retain completed slots. Neuroglancer keeps its own request limits.
  - After cancellation, release unfilled reservations. If existing tables and entries are unchanged, keep the
    generation. Otherwise advance it so the next binding refreshes both textures. During uploads, the residency
    manager protects any existing R8 backing from reclamation so it cannot invalidate its own generation.
    A transfer exception invalidates potentially incomplete mappings. Ordinary source read failures leave just the
    failed pages unmapped.

  - Vulkan normally batches changed page-table regions in one transfer. Each fill tracks at most
    one bounding box per physical table block. Track newly reserved entries (including empty pages),
    displaced brick mappings and the entire cleared block when a table slot changes owners. After reads finish,
    pack the final CPU rows directly into one staging allocation. Copy all disjoint boxes with one transition
    pair and one wait. A cancelled fill can defer its boxes until the next bind or combine them with
    another fill. Patch only an initialized, pinned texture when the tracked changes cover every generation
    since its last successful upload. A generation gap, recreated backing, full coverage or
    `--atlas_vk_partial_page_table=false` requires a full copy.
  - `--atlas_vk_log_paging_memory` adds a `VK paging memory` record after each completed nonempty fill.
    Match it to `VK paging` by frame, channel, round and generation. Brick, directory and table times include
    host work and waits. Table bytes count actual copies during the fill, while box bytes include unchanged
    entries enclosed by the boxes. Texture restoration outside the fill is excluded. The snapshot counts each
    image payload once across this device's host shadows and the process-wide region cache. Shared payloads
    appear in both component totals. Do not add the host totals across devices. Device residency, scratch,
    staging and readback counters describe tracked allocations at sampling time. They exclude allocator
    overhead and cannot establish peak process memory. Keep this flag off for timing runs because walking
    the caches can affect subsequent work.

    The current image and channel contribute `channel_shadow_bytes` to the device's converted R8 copies.
    `channel_shared_bytes` measures their overlap with the region cache. The separate source tile cache
    contributes `source_tile_bytes` and is excluded from `unique_host_bytes`.

    To estimate capacity evictions over an interval, subtract consecutive `region_evictions`,
    `source_tile_evictions` and corresponding `*_evicted_bytes` samples from the same rendering
    thread. These totals include capacity trims across workers and exclude explicit removals and clears.
    Atlas samples each counter independently, and concurrent threads can log samples out of order.
    Evicted bytes describe cache entries. Other owners can keep the payloads alive.

    On unified-memory devices, check system memory pressure alongside GPU residency.
    See the [paging experiments](VULKAN_RENDERING_ROADMAP.md#3-bound-memory-and-feedback-bandwidth).

- Progressive accumulation
  - OpenGL and Vulkan share `paged_ray_traversal.glslinc` for discovery, empty-space traversal
    and sampling. Reuse the bounds of the current brick or empty directory. Jumping straight to
    a face can shift subsequent samples or cross a resolution change. Discovery must still report
    resident bricks to keep them in the working set. Preserve the inclusive exit sample across
    pauses and follow the [ray-state conventions](Atlas_Image_Paging_and_Progressive_Rendering.md).
    Use `needsRayProgressGuard` for both discovery and sampling. Changing the sampling rate
    can change the OpenGL shader header and both Vulkan pipeline keys even at a fixed level count.
  - In the OpenGL production and benchmark raycasters, `sampleBlock()` reuses the logical brick
    selected by the outer loop. Subtract its origin from the clamped voxel to get the local offset
    for both the bounds check and the cache address. Check the lower face separately because unsigned
    subtraction can wrap. Keep the fractional coordinate, two-voxel halo and filtering identical
    between these shaders so raw MIP and screen-space audits sample the same data as the viewport.
  - Paged raycasting and both slice paths use `paged_image_sample.glslinc` in each backend. OpenGL also
    uses it for the benchmark raycaster. `Z3DShaderManager` expands direct, quoted includes from the Qt
    shader resources before compiling the shader with its generated header. Keep the OpenGL helper in
    `Resources/shader` and its Vulkan bindless counterpart in `Resources/shader/vulkan/include` in sync.
    Compute the fractional position relative to the clamped logical voxel before adding the physical cache slot.
    Moving a brick can otherwise change a filtered R8 sample just enough to move the winning MIP peak
    from one side of a slice to the other. Preserve strict peak comparison and the frontmost exact tie.
    - Each `Z3DImgFilter` owns the saved `High-precision paged interpolation Bool` parameter, off by
      default. Apply it to `Z3DImg` on attachment and before parameter invalidation. Restart ray and
      slice accumulation for all eyes on a change. The resident R8 bricks remain valid. Preview,
      non-paged data and page discovery keep their existing behavior.
    - `Z3DImg::pagedSamplingParameters` packs inverse physical extents in xyz and the number of
      phase steps per voxel in w. Resolve the method from `w > 0` once per draw, after cache
      allocation. The raycaster, benchmark and both slice paths use the same policy.
      Keep the method choice outside the inner sampling loop.
    - OpenGL links a `Z3DPagedShader` program on first use of each method for a renderer header.
      Hardware programs define `ATLAS_PAGED_HARDWARE` and receive the sampling vec4. Explicit
      programs omit the scale uniform. Changing the header drops both linked programs. A precision
      toggle alone reuses them. Keep page textures bound after the target layer is selected.
    - Each OpenGL image renderer tracks the `LEVEL_COUNT` used to prepare its current shader header.
      Check it against `Z3DImg::numLevels()` before block discovery for volumes, transfer-function
      planes and colormap slices. The volume entry also serves raw MIP and screen-space audits.
      Without physical spacing a scale edit can change the hierarchy depth. Replacing an image
      can do so even with the same channel count. Rebuild discovery and sampling headers together
      on the rendering thread with a current GL context. Transform callbacks need no GL work.
      The scale regression compares the intermediate scaled image with a constant-depth control.
      Checking only the return image misses a stale shader that mistakes a paged level for preview.
    - Both Vulkan PageData writers retain the vec4 at byte 32, preserving the 64-byte header and
      level offsets. Include the hardware flag in the progressive, planar and colormap pipeline
      keys and specialize fragment constant 72 from the same vec4. Both hardware grids share one
      variant. Block discovery, dense and preview pipelines remain independent of this choice.
      With `--v=1`, check `Paged interpolation` for the selected grid and `GL paged interpolation
      program` or `VK paged interpolation pipeline` for creation of a new variant.
    - `Z3DPagedInterpolation::stepsPerVoxel` uses the same rule for all drivers. High precision or
      any physical cache edge above 2048 texels selects zero steps. The shader then interpolates
      eight integer texel reads with logical weights. The two-voxel halo supplies neighbors across
      brick faces.
    - Otherwise, use 8192 steps per voxel along each axis when all three extents are powers of two
      and 256 steps along each axis for every other shape. Round the logical phase once with
      `roundEven` before adding the physical slot, then make one linear lookup at LOD zero.
      Neither grid changes the cache size, ray step or R8 storage.
    - Binary32 retains 13 fractional bits through the last slot at the 2048-texel limit.
      Power-of-two normalization preserves the finer grid. Other reciprocals can introduce a
      slot-dependent error near interpolation weight midpoints. The 256-step grid avoids those
      midpoints for samplers that round weights to the nearest 1/256. Other rounding rules could
      behave differently. See the [relocation results](VULKAN_RENDERING_ROADMAP.md#3-bound-memory-and-feedback-bandwidth).
    - Multi-device export workers share the image setting and apply the rule to their own caches.
      High precision selects explicit interpolation on every worker. Floating-point results can
      still vary across devices.
    - Use the [paged sampling check](PAGED_SAMPLING_TEST.md) to investigate a new driver.
      `util/benchmark/qualify_paged_sampling.py` runs the full relocation sweep, revision 2
      shader checks and application exports for each selected backend. `runPagedSamplingProbe`
      writes the numerical results to a new JSON file. Keep this diagnostic independent of
      renderer startup, shader selection and saved settings.
    - Check sampling accuracy separately from repeatability. Linear filtering can round interpolation
      weights enough to change which of two close peaks wins, even when both camera visits agree.
      For a numerical check, interpolate the eight cached texels at the actual logical sample position
      relative to texel centers. Compare the winning step and its position relative to the slice as well
      as intensity. Verify that diagnostic outputs preserve the ordinary image before interpreting a trace.
  - `Z3DImgRaycasterRenderer` tracks the current channel and completed draws per eye. Each draw swaps
    `m_lastRaycastAccum` and `m_currentRaycastAccum`. Progress is a display estimate. The renderer advances a
    channel when paging finishes or it reaches the configured limit (default 100 draws). On that last draw,
    both shaders resolve accumulated samples at the first unavailable page without a final readback.
  - A paused MIP or Local MIP ray stores the exact floating-point peak across the four channels of the
    RGBA16 accumulator. Rounding it to a single normalized channel can let an equally bright sample farther
    along the ray replace the first peak on resume. Completed rays store premultiplied color as usual.
  - A known-empty page must render like the same samples in a mapped brick with zero intensity.
    Zero can end a Local MIP peak or contribute opacity through the current transfer function.
  - Vulkan can store two to four resident channels in one texture. Keep each channel in a fixed component
    across visibility changes. Only replace one component when the texture is resident, exactly one
    source generation changed and the device's update pipeline is ready. Use a compatible integer
    view to preserve the other bytes. Initial loads, restores and other edits upload all components.
    Keep staging writes disjoint from pending GPU reads and wait for completion before publishing
    the new generations. Paged images retain separate caches.
  - In a shared ray traversal, track each visible channel's peak or DVR opacity and depth independently.
    Preserve the separate draws' layer precision, depth ordering and tie rules.
  - DVR may fetch one voxel ahead. Keep the original step sequence, compositing order and first-hit
    depth. Single-channel resident and preview draws can reuse the transfer color at exactly zero
    within a ray. Zero can have opacity, so each occurrence still contributes independently.
    For resident volumes, carry the next voxel across inner loops and include the exit face.
    For paged volumes, finish the pending sample before leaving the brick or pass unless the ray has
    already reached full opacity.
  - DVR treats transfer opacity as the opacity at sampling rate one. Scale transmittance with the
    reciprocal rate at the selected level. The linear compatibility path caps each scaled opacity
    before weighting color and alpha. Keep ISO and X-ray scaling independent of the DVR preference.
  - Cache transfer functions and slice colormaps by lookup-table width and generation. Compare generations
    for equality. Loading scene colors or switching animation keys must refresh a changed table even when
    the channel and image remain the same. The image supplied to the histogram editor during rendering
    has its own change signal so attaching it does not cancel an otherwise valid preview.
    Histogram workers retain immutable channel pixels independently of the editor. Only start scans
    while the editor is visible. Keep at most one scan active per editor and publish the plot and
    bounds together only for the current image. A domain edit must publish both endpoints together
    and preserve their precision when the controls refresh.
    Refresh both display range limits and values together. A reply from the rendering thread must
    never overwrite a newer pending edit. Intensity scaling requires a nonzero interval, even for
    constant images. Other spans, such as cuts, can select a single plane.
  - Both backends call `volume_refinement::finishChannelAfterDraw` with the paging result and round-limit
    condition separately. A CLI export warns once per process only if the limit ends refinement before
    discovery can confirm completion. A full discovery buffer can leave completion uncertain even when
    the image already matches a longer render.
  - The Vulkan completion hook records the page-fill result for the matching stream, eye, generation, channel
    and round. The draw checks that the page-cache generation still matches. `Z3DImgFilter` checks both
    renderers after flushing the script and resets the affected eye on failure or cancellation. A switch
    from an interactive paged preview to capture invalidates the previous result even at the same size.
  - Blocking captures request one discovery sample per output pixel. Slices use the preview for individual
    pixels that cannot fit in the cache. A failed preview or block read stops capture before the affected
    frame is saved. Interactive views retain available data and send a queued status-bar warning.
    Direct exports convert OpenGL BGRA or Vulkan RGBA into straight-alpha image planes, omitting guard
    pixels. Keep the row order until assembly applies the frame's orientation.
    The engine isolates temporary tiles per export. During assembly, `Z3DAnimationTile` checks each
    tile's dimensions and checksum before pasting its pixels. A failed tile stops the affected frame
    from being saved and leaves any existing video in place.
  - See [image paging](Atlas_Image_Paging_and_Progressive_Rendering.md) for the completion protocol and
    [the Vulkan roadmap](VULKAN_RENDERING_ROADMAP.md) for the constrained-cache reproduction.

- Aliases and Correctness
  - `ZImgDoc::makeAlias(id)` returns a new ID pointing to the same `ZImgPack` (shared backing data). Each 3D alias gets its own `Z3DImgFilter` with independent transforms and parameters.
  - Shared scratch resources (entry/exit RTs, layer-array RTs) must not be reused across aliases within the same frame while GPU work may still reference them.
  - Fix in `Z3DImgRaycasterRenderer`:
    - We release any old entry/exit lease at the start of `prepareEntryExit()`.
    - We no longer release the entry/exit lease at the end of a draw; it stays alive until the next `prepareEntryExit()` (move-assign releases the previous lease). This prevents the pool from handing the same underlying texture to another alias in the same pass, which previously caused a visible misplacement when mixing full-res and fast paths.

- Slices Path
  - `Z3DImgSliceRenderer` renders plane geometry with 3D texture coordinates and merges channels; full-res block-ID/voxel cache logic mirrors the raycaster’s but for slice geometry.
  - OpenGL and Vulkan use linear filtering for resident intensity slices and previews. OpenGL creates the
    shared channel texture with linear filtering and leaves that state unchanged across draws. Paged
    slices use the volume's trilinear interpolation policy. At native resolution an orthogonal slice
    samples the center of the selected voxel layer, so interpolation stays within the plane. Oblique
    planes and coarser representations can interpolate between layers.
  - A dense, non-paged single-channel Vulkan slice selects its texture binding from logical-device capabilities. When
    `VK_KHR_push_descriptor` is enabled and `maxPushDescriptors >= 2`, the draw pushes the volume and colormap as two
    combined-image-sampler descriptors at set 0, bindings 0 and 1. The push-descriptor layout owns immutable volume and
    colormap samplers, and the command-buffer-local writes occur during recording without mutating a descriptor pool.
  - When either push-descriptor requirement is absent, the same dense slice uses the set-0 bindless sampled-image
    table plus the shared image-indices UBO. Selection contains no vendor check, and neither path introduces a CPU-rendering
    or OpenGL bridge fallback; both use the normal Vulkan texture upload and residency machinery. Paged slices bind their
    page directory, page table, image cache, volume, and colormap through the bindless/indices/page-data layouts.
  - For each eye, `Z3DSliceProjection` transforms the plane of the largest drawn triangle to full-frame
    window coordinates in double precision. A clipped oblique mesh can retain unused cube vertices.
    Use the triangle indices to avoid fitting a plane to those vertices. Rasterization determines
    coverage and texture coordinates. The shared `slice_depth.glslinc` evaluates window depth at each
    full-frame pixel center with the raycaster's depth coefficients. A degenerate or edge-on
    plane falls back to raster depth.
  - Vulkan passes the equation for each slice through `colormap_slice.vert` using per-draw push constants.
    This keeps view-dependent data out of the cached vertices. Retain the explicit depth write on all
    three Vulkan color paths. On Intel UHD 630 with MoltenVK, an implicit write could leave the next
    pass sampling zero. If no plane intersects the image, discard the previous slice result.
  - Vulkan slice backend uses GPU block-ID compaction (see `block_id_compact_*` shaders) and a raycaster-style progressive schedule:
    - First present records a fast preview (progress=0.5).
    - Slice and planar discovery rasterize geometry using only the page dimensions in `PageData`.
      Defer texture preparation until the fill or draw. On a cold cache this moves initialization into
      the fill counters, so use whole-frame transfer statistics when comparing upload costs.
    - After the discovery fence, parse the block IDs and publish the page metadata before drawing that channel.
    - Refine one channel per interactive step and merge it with the preserved layers of the other channels.
    - The progressive path avoids `executeImmediate()` (no per-slice/per-channel submit+wait loops).

- Compositor Integration
  - Filters render into their own RTs per eye and then copy/blend into the compositing chain using `Z3DTextureCopyRenderer`.
  - Vulkan raycaster and slice layer-array merges require real color and depth 2D-array attachments and share the
    algorithm in `image2d_array_compositor_common.glslinc`. Color stays in the set 0 bindless table. The merge pushes
    the samplerless depth array at set 1, binding 0 when `VK_KHR_push_descriptor` is enabled and `maxPushDescriptors >= 1`.
    Otherwise depth also uses set 0. Both variants declare sampled-image uses for residency, depth layout, aspect
    and synchronization.
  - Bound boxes are drawn as local overlay with depth test and alpha blend after the main pass.

User-Facing Behavior (summary)

- Toggling full-res on a downsampled volume triggers a quick preview followed by progressive refinement. Disabling full-res reverts to fast rendering.
- Aliases of the same image share memory but keep independent view settings and transforms. The Atlas agent can create aliases via the Scene RPC `MakeAlias` (tool: `scene_make_alias`) to stage multiple alternative views of the same backing data.

- Invalidation and Progressive Reset Policy

- Invalidation: Filters are invalidated by parameter changes, by global camera/viewport changes, and when the engine applies a new compositor output size.
  - `Z3DBoundedFilter` connects camera changes (see `z3dboundedfilter.cpp`) and calls `invalidateResult()` which marks outputs invalid.
  - `updateSize(targetSize)` on any filter is called by the engine when the compositor output size changes and ends with `invalidate(AllResultInvalid)` by default. Filters that need explicit sizing (e.g., `Z3DImgFilter`) override this to use `targetSize` as their desired render resolution.
- Cancellation-first policy (centralized in `Z3DImgFilter::invalidate`):
  - On invalidation, the image filter requests cancellation through `Z3DRenderGlobalState` if a render is in progress.
    Ordinary render sources have exclusive pointer ownership. Regional preparation records an idle cancellation checkpoint
    before applying participant state; an external request invalidates that checkpoint even though no source is installed yet.
  - Each `Z3DImgFilter` also sets a small internal flag so it can ask its renderers to reset at the start of the next `process()` call (a safe point). Renderers expose reset as an internal operation (friend access) — it is not part of the public API.
  - Renderers also periodically check the token and may throw a cancellation exception during long passes; they perform their own safe reset in the catch paths. Together, this guarantees a clean progressive restart across all image filters without mutating state mid-pass.
  - UI/RPC callers that need better responsiveness should request cancellation explicitly before queueing work onto the rendering thread. Do not reintroduce generic `QCoreApplication::processEvents(...)` pumping inside render loops to "fix" latency; that reopens mid-frame state-mutation hazards.
  - When orchestration is expressed via `ZVulkanLinearScript` (compositor/image filters), call sites must flush explicitly (`script.flush(...)`) so cancellation propagates; do not rely on destructor flush.

Scratch Resource Pool (`Z3DScratchResourcePool`)

- Purpose: reuse heavy render targets (block-id FBOs with multiple integer attachments, entry/exit 2D arrays, layer arrays, temp 2D FBOs) across passes and filters.
- Leases: move-only RAII (`RenderTargetLease`) that marks a slot in-use until released or destroyed; each lease records the producing `ScratchImageDescriptor` plus the backend (`RenderBackend`) so renderers can branch between `glRenderTarget()` and `vulkanScratchImage()` as the façade evolves.
- `Z3DRendererBase` borrows the addresses of persistent leases to release targets during a backend
  switch. Keep their storage stable through the final switch. During teardown, each lease returns its
  slot through RAII. The base destructor must never access leases owned by derived filter members
  that have already been destroyed. The engine's scratch pool outlives the leases.
- Growth: OpenGL slots grow to match requested size/attachments and shrink only when `trim()` removes free slots. Vulkan acquisition must reuse exact/compatible free slots first, and if the only compatible slot is still pending deferred release, it waits for that release before allocating another slot.
- Vulkan residency: Vulkan scratch slots own stable logical `ZVulkanTexture` objects whose backing `VkImage` allocations are demand-resident. Free-slot trimming can release backing without host backup. Cold leased-slot pressure eviction must run only after a submission safe point; it preserves attachment contents in host memory before releasing backing, then restores them when a later pass declares that contents are required. When a slot is reused, the same texture object is made resident again or retargeted in place, so bindless descriptor entries are rewritten at their existing indices instead of being consumed by residency changes.
- Debugging/memory: `describeMemoryUsage(detailed)` returns a breakdown; Vulkan entries report resident backing memory only. `describeReuseStats(detailed)` reports GL/Vulkan scratch acquisition counts, reuse classes, peak slot/texture counts, residency recreates, and pressure recovery events. Counters `creationCounter()`, `changeCounter()`, and `reuseStatsCounter()` help detect slot churn, resize, residency changes, and reuse activity.
- Best practices:
  - Acquire–use–release within the same frame.
  - Prefer release-before-acquire when you know you’re about to re-request the same category to avoid transient duplication.

Transparency Methods

- Geometry transparency:
  - Blend No Depth Mask / Blend Delayed (dual FBO passes)
    - In Vulkan Blend Delayed, a Stay On Top slice can still obscure a volume in front of it. Use OIT when
      the relative depth of these layers matters.
  - Dual Depth Peeling (multiple layers with depth/alpha peeling)
    - Vulkan has two implementations for DDP-quality transparency: classic multi-pass DDP and exact OIT via a per-pixel fragment list (PPLL).
      The selection is controlled by the `Transparency` parameter (`Dual Depth Peeling` vs `Per-Pixel Fragment List (PPLL Exact)`).
    - Dual depth peeling must continue while a depth interval still contains interior fragments, even when
      the rear layer is transparent. Test opaque depth on the geometry, never on the fullscreen back-color blend.
      Alternate depth and front color between passes. Both backends blend the temporary back color
      immediately, so the next peel can clear and reuse that attachment.
    - Mesh peels shade only the current interval endpoints on both APIs. Keep clipping and texture sampling
      outside this decision so every fragment retains its depth and implicit texture derivatives.
      The OpenGL normal and transparency programs share `mesh_func.frag`.
    - When only composited images enter a peel, each supplies at most one depth per pixel.
      One peel removes both endpoints, so round half the image count up and respect the configured
      pass limit, which includes initialization. Translucent geometry can contribute many depths.
      Skip convergence checks when no further peel can run.
    - Vulkan DDP reads the remaining-work flag between chunks of `--atlas_vk_ddp_cpu_chunk_passes` passes.
      The back-blend shader marks pixels with a surviving depth, including a single remaining layer.
      Direct draws need the mask only before readback. Use the same bounds for peeling and blending.
      With `drawIndirectCount` enabled, later passes in each chunk can skip geometry after convergence.
      A nonpositive chunk size records the full loop in one submission for diagnostics.
    - Direct peels replay the same coverage against read-only opaque depth. Every peel shader must preserve the
      accumulated front color even when its fragment falls outside the current depth interval. Indirect draws can
      skip that geometry, so the compositor preserves the front color independently.
    - DDP submissions need a convergence flag. Only indirect gating needs the count pipeline and argument buffers.
      Each indirect command keeps its original buffer and offset until submission completion, including across
      arena growth. Other submissions bind a placeholder for the shared OIT flag.
    - PPLL count and store must agree on coverage. Screen-aligned cones share a single pipeline
      so the compiler sees the same intersection calculation in both passes. The pass flag
      distinguishes counting from storing even when the result is empty. The scan saves each
      pixel's offset within its block and clears its counter for store. The CPU appends the
      exclusive block prefixes to the store parameters. Store and resolve add the corresponding
      prefix to each offset, including the next pixel's own prefix across a block boundary.
      The last list ends at the exact scan total. Spare allocation capacity never
      extends a list. Store discards excess writes and resolve skips unwritten records.
    - PPLL atomic appends have unspecified order. Resolve rejects invalid and opaque-occluded
      depths and leaves the color and depth records immutable. Short lists use insertion sort
      on private indices and depths. For longer lists, resolve copies the private prefix
      into the index workspace before heap-sorting the complete list in O(n log n) time.
      Composite distinct depths front to back. Transparent fragments at exactly the same stored
      depth form one layer with opacity-weighted mean color and transmission equal to the product
      of their transmissions. Use a fixed summation order for repeatable rounding. Color must
      never decide which surface is in front. The opaque surface still wins at equal depth.
      Keep the compiled fragment array stride in sync with `ZVulkanPPLLStorage` for allocation and export budgeting.
    - The list resolve selects its opaque-depth binding from logical-device capabilities. When `VK_KHR_push_descriptor` is
      enabled and `maxPushDescriptors >= 1`, resolve pushes one samplerless sampled-image descriptor at set 1, binding 0;
      otherwise it uses the set-0 bindless sampled-image index and push constant. Both variants keep the PPLL buffers at
      set 3 and bind either the opaque-depth image or the existing white placeholder when no opaque depth is present.
    - The PPLL list resolve enables `LessOrEqual` depth testing and depth writes. When compositing into an initialized
      target, resolve must load that target's depth attachment; when starting a new target, it clears depth to `1.0`.
      Count/store share the output depth only when no separate opaque-depth attachment is supplied. Weighted Blended has
      the same conditional load/clear requirement; Weighted Average and DDP use an `Always` depth comparison for resolve.
  - Weighted Average and Weighted Blended (OIT approximations)
    - Weighted Average and Weighted Blended test the sampled image depth against opaque surfaces
      during accumulation. At equal depth the opaque slice wins. This comparison is independent of
      the strict MIP intensity comparison along each ray.
    - OpenGL and Vulkan share `weighted_blended.glslinc`. It computes weights using positive view
      distance and maps the estimated distance back to window depth during resolve. Use the same
      projection coefficients for accumulation and resolve, including for orthographic views.
    - Both image paths receive premultiplied colors. Accumulate the color directly in Weighted Average.
      Multiplying by opacity again darkens translucent layers.
    - Keep the Vulkan lighting buffer offsets in sync with `lighting.glslinc`. The two fog density
      scalars occupy adjacent four-byte slots. Padding between them shifts the screen size, weight
      scale and depth coefficients even though the overall buffer size stays the same.
    - The resolved depth is approximate because the accumulated weights can saturate or combine multiple fragments.
      In both scene and Stay On Top merges, composite the surviving Weighted Blended color over the opaque layer
      with premultiplied alpha. Comparing that depth estimate with the opaque layer again can hide visible fragments.
- Vulkan image and Stay On Top composites sample the current scene and write to a different target. Alternate
  scratch targets while another overlay, supersample resolve or transform handle pass needs to sample the scene.
  The last full-screen pass writes to the output target before selection boxes, axes and readback.
- OpenGL and Vulkan OIT collect transparent images once. Each image is tested against the opaque depth of its own group
  (scene or Stay On Top), including when that group contains no transparent geometry. When both groups use PPLL,
  finish the scene submission before reusing the fragment buffers for Stay On Top. Retain each pair of merge inputs
  through the submission that samples them, including after intermediate readbacks.
- With one merged image and no transparent geometry in a group, each pixel has at most one transparent fragment.
  Vulkan PPLL can resolve it directly. Read opaque depth at the exact output texel, even when upsampling the image.
  Keep only fragments strictly in front of the opaque surface or far plane. Leave opaque color and depth intact
  for the final blend and any subsequent volume refinement. OpenGL dual depth peeling can resolve directly when
  a peel is allowed and the group has no opaque depth input. Preserve premultiplied color and representative depth.
- Under a strict Vulkan export budget, the opaque depth source and peeling attachments must fit
  together. Use their minimum combined size to skip impossible opaque draws. Check actual residency
  again at peeling time because other resources can become reclaimable between passes.

Stereo and Screenshots

- Perspective stereo converges at the camera target. Changes to clipping planes must leave both eye
  positions unchanged. Orthographic views use parallel rays with an offset based on the current frustum.
  Keep the legacy eye separation angle in scene and animation data for compatibility.
- The canonical engine may tighten the perspective near plane for Normal-mode SWCs with or without
  static filled meshes. Keep the full scene far plane. Bound the full frame and both eyes together
  and use the same range for drawing, picking and every tile. Keep the scene range for streamed meshes,
  wireframes, glow, selection overlays, bounding boxes, other object types and other SWC modes.
- Group whole triangles for clipping. A triangle lies inside the box of its vertices even when every
  vertex is offscreen. Use the triangle's box center only to choose a group. Reuse local bounds across
  affine transforms, rebuild them on geometry changes and invalidate cached depths on bounds changes.
  Transform SWC centers with the object and apply size scale to world-space radii.
- Advance the near plane only with a lower bound on the depth of every potentially visible point.
  For a box centered at `c` with half extents `h`, the minimum along a direction `v` is
  `dot(v, c) - dot(abs(v), h)`. The maximum uses addition. Reject a box only if one plane excludes
  the entire box, or its minimum depth cannot lower the current limit. This protects geometry inside
  the original clipping range. The scene's existing minimum near distance still applies.
- For playback and export, resolve requested clipping changes once after the frame's tracks run on
  the engine thread. Keep bounds and cut planes current throughout. Queue engine-bound tracks together
  in backend, camera and object order. Discard an update if its original binding no longer exists.
  Scrubbing stays asynchronous. Key capture waits for pending seeks before reading the pose.
- Convert pan and object drag distances at the focal plane from the screen delta. Changing only
  depth precision must leave the same drag displacement. Once a drag has moved, apply any remaining
  delta on release using the same transform as a move. Let selection listeners see the release
  and allow refinement to resume immediately.
- Geometry picking uses top-left widget coordinates. After device scaling, convert to bottom-left
  attachment rows with `height - 1 - y` for object, depth and neighborhood queries. Camera helpers
  use window depth in [0, 1]. Only OpenGL needs a conversion between that range and clip-space Z/W.
  Stereo shares one picking target for the right eye. The engine completes both eyes before
  dispatching input. Clear the target to an empty hit and far depth even when the last geometry
  or transform handle disappears.
- Select runtime mesh detail once for both eyes before cropping the frame. Include chunks visible to either
  eye and use the finer requested detail where both see a chunk. Resolve parent fallback on that shared
  selection so a coarse parent cannot overlap detail requested by the other eye.
- When all tiles of a mesh frame are rendered together, reuse still-image assembly and the direct
  animation writer if the CPU and memory budgets permit concurrent frames. Keep disk-backed tiles
  for tighter budgets and for scenes with image layers, including layers hidden at the start.
  Visiting one tile across frames preserves volume cache locality.
- Finish direct frame assembly and orientation on the rendering thread before handing the image
  to a CPU writer. Drain writes on every exit and check for errors before replacing an existing
  video or starting the encoder. Single screenshots remain synchronous.
- Keep ray inputs, intermediate layers and accumulation state per eye across progressive passes.
  Queued retries and refinement use the latest interactive mode. Mono and right share output storage,
  so switching modes requires recomposition even at the same size. A stereo capture must leave the
  canvas and its picking map at the interactive view.
- Assemble all tiles for each eye before resizing it. For half side-by-side output, resize the eyes
  independently so the filter cannot sample across the join. The right eye gets any odd column.
- Screenshots: a single shot uses the current canvas size. `makeZ3DTileDescriptors()` produces the validated descriptors
  used by tiled still and animation export. Each descriptor stores the full output extent, a bottom-left-origin valid
  output rectangle, and guard width, and derives attachment geometry, normalized frustum bounds, and top-left assembly
  origin. Guard regions may extend outside the full output; assembly copies only the valid rectangle. Descriptors are
  traversed bottom-row-first in serpentine order. Direct export and worker rendering use the same descriptor geometry.
- When enlarging an image layer for supersampled composition, clamp its color and depth samples
  to the outer texel centers of the full frame. Keep neighboring samples across internal tile edges.
  Apply the same bounds when counting and storing PPLL fragments.
- `Z3DRenderingEngine::setRenderingRegion()` updates the shared tile descriptor and camera frustum.
  Geometry and gradient backgrounds share `RendererViewState::fullViewport()`. Compute the full-image
  pixel center before normalizing so rounding stays independent of tile placement and supersampling.
  Clearing the region restores the full frame. The axis square uses the shorter full output edge.
  Each intersecting tile draws its portion with a cropped copy of the axis camera at the integer guard offset.
  This also covers an axis that spans multiple tiles or interactive regions.
- For meshes on both backends, use the full projection for each eye and crop clip-space XY
  to the guarded tile in `mesh_projection.glslinc`. Keep the viewport local and preserve Z and W.
  Color, depth, picking and transparency passes must agree on vertex positions. Test silhouettes,
  gaps and motion against the geometry first. Use untiled comparisons to detect residual edge
  differences, allowing for rasterization rounding at individual samples.
- Evaluate the fog gradient across the full image. Its tile endpoints can extend past the image
  when guards are present. Keep the geometry attachment size through deferred Vulkan submission
  so the supersample resolve cannot change the gradient.
- Include the active fog mode in Vulkan pipeline keys for lit geometry. Supply the fog and primitive
  constants together because each specialization call replaces the entire map for that shader stage.
  Picking, depth initialization and fragment counting stay independent of fog. Keep the orientation
  arrows lit and exempt from scene fog because their camera has its own depth range.
- Sphere and cone intersections use the full projection for each eye and the actual draw viewport.
  Keep the signed tile offset and supersampling scale in the pixel mapping, including for picking and
  axis overlays. The rasterized bounds must cover every possible hit. The intersection determines the
  final silhouette and depth. Both backends share this math in `geometry_ray.glslinc` and `cone_hit.glslinc`.
- Tiled perspective draws can skip a solid SWC only when its entire padded box lies outside one
  side of the guarded tile for that eye. Keep selection overlays, picking, layer composition and
  full-scene camera clipping independent of this draw decision.
- `makeZ3DFixedRegionDescriptors()` creates one stable, left-to-right, full-height physical-pixel region per interactive
  participant. It distributes remainder columns to the first regions and covers the output exactly once. Interactive region
  guards derive from the active supersampling and glow screen-space support and are cropped before presentation. Before a
  participant ready buffer changes output or guard geometry, the pool retires the presentation attachment used by callbacks
  that borrow that buffer.
- Interactive multi-device rendering is mono and does not split stereo eyes into tasks. A stereo request uses the canonical
  direct path. Screenshot, animation, and other nonregional work temporarily restore the canonical full-output viewport;
  regional rendering resumes afterward when enabled.
- Top-level capture entry points emit coarse progress updates through the existing `progressChanged(int)` path so users can see screenshot/export preload / render / save progress without introducing a separate progress UI contract.

OpenGL Context and Shaders

- Context: offscreen `QOffscreenSurface` + `Z3DContext`; `glbinding` used for function resolution and optional debug callbacks.
- Shader headers: `Z3DRendererBase::generateHeader()` injects `#version`, fog, clip planes, light count; renderers add feature defines (NUM_VOLUMES, MAX_PROJ_MERGE, ISO, etc.).
- Each `Z3DShaderGroup` owns its linked programs. Resolve a pass on first access, including attribute
  queries during vertex array setup. Changing either shader header invalidates every pass, even those
  currently inactive. Keep uniforms local to the renderer when reusing compiled shader objects.

Filter Wiring and Parameters

- Pipeline: `Z3DRenderingEngine` owns a linear pipeline of filters and a single `Z3DCompositor` at the end; it also tracks the current geometry and volume filters and exposes them to the compositor.
- `Z3DFilter::invalidated()` is edge-triggered and represents the direct pipeline's physical valid-to-invalid transition.
  3D views connect it directly to `Z3DCompositor::invalidateResult()` so only the compositor is invalidated.
- Parameters: `ZParameter` subclasses emit `valueChanged`; `Z3DFilter::addParameter` wires them to `invalidateResult()` by default.
- WidgetsGroup: `ZWidgetsGroup` trees drive UI construction and change notifications; engine watches these groups to emit view-setting change signals.

Aliases

- Docs (e.g., `ZImgDoc::makeAlias`) create a new id referencing the same backing pack; views/filters are instantiated per-id, so transforms and rendering parameters are independent.
- Rendering state (progressive caches) remains per-filter; scratch resources are shared via the pool but guarded by lease lifetime to prevent cross-alias reuse bugs.

Performance Tips (dev)

- Avoid reallocating FBOs mid-frame — stick to pool leases.
- Keep `m_outputSize` consistent across renderers that collaborate in a pass.
- Use `--v=1` to sample stage timings; wrap expensive sections with `ZBenchTimer`.
- For very large volumes, tune `atlas_image_block_size` and sampling rates; avoid over-aggressive sampling in DVR.

Additional Architecture Notes

- Object/Pack/View separation
  - Documents own object lifecycles and actions; packs back data; views/filters encapsulate render logic and parameters.
  - Aliases share packs only; everything above the pack (parameters, transforms, selections) is per-ID.
  - Complete Vulkan worker engines share document-owned objects and packs but own independent views, parameters, filters,
    progressive state, scratch resources, and device resources. State publication, document subscriptions, canonical
    interaction ownership, and regional read-only query normalization are specified in
    [VULKAN_MULTI_GPU_DESIGN.md](VULKAN_MULTI_GPU_DESIGN.md).

- Frame orchestration
  - Rendering thread drives a loop of: size propagation → invalidation → progressive processing → compositor blend.
  - Engine exposes `renderFast()` (single progressive step) and `render()` (loop until complete or canceled).

- Device Pixel Ratio (HiDPI)
  - `Z3DGlobalParameters::devicePixelRatio` feeds into pixel-to-eye conversion (e.g., `ze_to_screen_pixel_voxel_size`) to keep sampling consistent across displays.

- Debugging GL state
  - Enable `--atlas_debug_opengl` for per-call error checks (costly); `--atlas_log_glbinding_context_switch` to audit context switches.
  - When diagnosing rendering differences across devices, log `Z3DGpuInfo::instance().logGpuInfo()` output for driver/features.
  - GPU caps source: `Z3DGpuInfo` reports GPU memory as a planning capacity. OpenGL first
    accepts true static-capacity extensions such as NVIDIA dedicated vidmem, then falls back to `ZGpuMemoryCapacityInfo`
    platform probes (DXGI dedicated memory on Windows, Metal `recommendedMaxWorkingSetSize` on macOS, DRM
    `mem_info_vram_total` on Linux; Linux ranks real render-capable PCI DRM cards ahead of obvious virtual/simple
    drivers, then selects the largest capacity in the best-ranked group). When the Vulkan backend is active, generic
    limits (max 2D/3D texture size, array layers, anisotropy, GPU memory capacity) come from the selected Vulkan
    physical device. Image fit and preview scales remain independent of each worker’s paging budget and allocation
    limit. OpenGL-specific strings and flags in that log are only meaningful under the OpenGL backend.
    `Z3DGpuInfo` is the process-wide capability view published by the canonical engine; headless worker initialization does
    not overwrite it. Each worker evaluates support through its own Vulkan context.
  - For Vulkan-specific details (device name, driver, limits, features, and extensions), call `ZVulkanContext::logGpuInfo()`.
    This logs a concise summary at INFO and full feature/extension detail at `--v=1`.

Vulkan device selection

- Each `Z3DRenderingEngine` executes rendering on exactly one logical Vulkan device. A canonical engine exposes its complete
  compatible `DeviceSelection` list for tile-worker construction. `configureVulkanTileWorkers()` installs the engine's
  private pool once for the exact selected index-and-UUID pairs; an empty span leaves direct rendering active. A selected
  canonical adapter reuses the canonical engine as one lane. Every other selection creates a dedicated
  thread/executor/full-engine lane. Before calling this exact configuration API, Vulkan canvas setup prepends the canonical
  selection to a nonempty list that omits it. If the canonical selection is already present, its position is unchanged.
  Generic and headless callers do not apply this canvas normalization.
- For mono interactive rendering, configured participant order determines stable left-to-right region ownership. Every
  unfinished participant renders its own guarded attachment and retains its own progressive, depth, and picking state. A
  participant notifies the canvas as soon as its readback completes; the canvas reads that participant's ready color buffer
  and updates the corresponding region without assembling a full CPU color frame or waiting to present other regions. The
  direct pixmap remains underneath the regional items. The pool still joins the participant tasks to report minimum
  progress, propagate failures, and expose read-only regional queries only after a completed regional frame has valid local
  picking/depth targets. The canonical engine dispatches every Qt input listener under the full camera frustum and owns all
  gesture, camera, object-editing, and document-mutation state. A positional picking or depth request is translated to the
  owning region and synchronously queries that engine's last completed attachment; invalidated regions benignly report no
  hit or usable depth until a new frame completes. Volume interaction uses the rendered volume depth from that owning
  region. Picking registration and query results use `(object ID, payload pointer)`, so aliases that share document data
  remain distinct through direct and regional mesh, SWC, and puncta interaction. Document-owned mesh pointers remain exact
  across engines. Engine-local transform handles use their stable 1-based handle index. A worker-local runtime mesh hit uses
  the object ID plus a per-filter token for canonical object-level selection; no canonical mesh pointer is substituted, so
  exact per-mesh selection remains limited to document-owned/current canonical mesh pointers. There is no hidden canonical
  full-canvas picking render.
  Worker-local invalidation schedules the existing canonical update path and invalidates regional queries; worker error
  signals are forwarded for diagnostics. Every external regional render entry republishes canonical engine-local state
  before participant preparation. Worker snapshots separate object and view identity from named filter values.
  Workers validate the complete topology before applying those values by name. Parameter order is local to each
  filter. The fast preview is one entry, and its queued full render is another entry whose progressive loop completes
  synchronously.
- For multi-tile fixed-size capture, all lanes claim tile indices from one atomic cursor, keep at most one submitted tile
  outstanding, and claim another only after collecting final readback pixels. Completed valid rectangles are pasted
  immediately into one checked, save-oriented CPU frame. The result is all-or-nothing: the first failure stops new claims,
  submitted tiles reach their readback ownership boundary, and no partial CPU frame is returned. A non-cancellation batch
  error removes the pool at the fixed-capture boundary. A capture that produces one tile remains on the canonical direct
  path.
- Empty selection, direct single-device rendering, OpenGL, and headless animation do not create or execute the pool. When no
  pool is configured, the direct path performs only inexpensive disabled-state checks; it creates no worker engine, worker
  render-state snapshot, regional pixmap, or routing state. Compatibility does not imply a speedup: fixed interaction is
  bounded by its slowest region, dynamic capture cannot retract a slow outstanding tile, and both routes can contend for
  CPU, driver, or shared-memory resources.
- On initialization, all physical devices are enumerated and logged. Devices are sorted by preference: discrete > integrated
  > virtual > CPU, then larger device-local memory capacity, then higher API version. Otherwise equal-ranked devices use
  their immutable Vulkan device UUID as the final ascending tie-break, so independently launched export workers resolve the
  same sorted indices even if the driver enumeration order differs. UUID does not override any capability preference and is
  included in the device log. `ZVulkanDeviceSupport` evaluates each device once against the complete Atlas contract: Vulkan
  1.3, a queue supporting both graphics and compute, portability extension and triangle-fan support where applicable,
  clip/blend/non-solid-fill/fragment-store features and limits, compute workgroup dimensions, dynamic
  rendering/synchronization2, descriptor indexing/capacity (including the shared OIT layout, eight-output
  Block-ID rendering, and PPLL combined fragment outputs), and required image format/usage/filtering combinations.
  The selected context finalizes set 0 after logical-device creation and publishes the resulting immutable support record.
- Update-after-bind selection charges only the device-owned bindless pool against
  `maxUpdateAfterBindDescriptorsInAllPools`: one copy of the five effective sampled-image table capacities plus three
  immutable sampler descriptors for each configured frame-executor slot. Backend transient and persistent pools do not
  use update-after-bind and therefore do not consume that device-global budget. The evaluator clamps bindless capacity to
  the exact shared reservation (or falls back to legacy descriptor limits), and `ZVulkanDevice` owns and verifies that
  single reservation for the private bindless pool. Per-stage clamping still reserves the
  fixed UBO, SSBO, storage-image, and maximum color-output footprint against `maxPerStageResources` or
  `maxPerStageUpdateAfterBindResources`; bindless pool construction reuses the evaluated effective capacities.
- `ZVulkanContext::physicalDevice()` returns the currently selected device. `deviceCount()` and `physicalDevice(index)` can be
  used for explicit per-device introspection. The selected index is exposed via `selectedDeviceIndex()`.
- `ZVulkanDeviceSupport::DeviceSelection` contains a preference-sorted index and expected physical-device UUID. Worker construction
  requires both to resolve to the same compatible adapter and does not fall back. Pool configuration rejects selections
  outside the canonical compatible list and rejects duplicate indices or UUIDs. A noncanonical lane initializes Vulkan only,
  creates no GL surface, publishes no process-global GPU caps, owns its own rendering thread and executor, and propagates
  reported filter or view construction failures to pool configuration.
- Prefer a Vulkan device at startup via `--atlas_vk_device_index=N` (sorted order), or use `-1` for automatic selection.
  A compatible preferred device is selected exactly. An invalid, out-of-range, or incompatible preference logs a warning
  with the reason and falls back to the first fully compatible Vulkan device in preference order. CLI selection is
  best-effort; strict `DeviceSelection` construction does not fall back.
- Headless animation export maps `--use_gpu_devices` according to the requested backend. Vulkan lists are supported on every
  platform and select indices from this preference-sorted list; OpenGL lists select EGL devices and remain Linux-only.
  The animation supervisor resolves the requested half-open frame interval and divides it into adjacent, nonempty ranges.
  Ranges are balanced by default; `--animation_gpu_device_frame_weights` optionally assigns positive integer frame shares
  corresponding one-to-one with `--use_gpu_devices`. One ordinary single-device Atlas process owns each active range;
  multi-range exports launch child processes.
  Each frame is assigned to exactly one process. That process retains ownership of its adjacent range, document, renderer,
  and caches for the range's lifetime. Tiled exports with a runtime mesh source and no image layers
  finish each frame together to reuse its mesh data. Other exports keep each tile across consecutive
  frames for image cache locality. Include hidden image layers when deciding because visibility can animate.
  Both orders assemble frames in parallel using each frame's readback orientation. Vulkan
  workers receive the corresponding `--atlas_vk_device_index` preference. The supervisor reads the animation metadata
  needed to resolve frame ranges; each rendering process performs the complete document and referenced-data load.
  The supervisor waits for every render process before reporting a failure. When compression is enabled, one final process
  encodes exactly the resolved frame interval after all ranges succeed. An explicit top-level `-platform` QPA option is
  relayed unchanged to render and compression children. Otherwise child QPA selection follows inherited
  `QT_QPA_PLATFORM`, when set, or Qt's default. On displayless Linux hosts, callers must select Qt's `offscreen` platform
  before startup. OpenGL device selection uses a separate surfaceless EGL context and does not require a particular Qt QPA
  plugin. Each child reloads the standard persisted user settings. The supervisor explicitly supplies the export, backend,
  device, range, and process-role flags. A rejected worker preference logs a warning and uses automatic selection, so export
  automation should treat those warnings as a possible sign that multiple workers fell back to the same adapter. An empty
  list retains the direct one-process path. With `--v=1`, the supervisor emits one wall-time summary for each successful
  range worker, including its requested device and frame interval.
- Use fast lossless PNG compression only for temporary animation frames that Atlas deletes after video encoding.
  Keep standard image settings for retained frames and screenshots. The supervisor must tell rendering workers
  who owns the frame directory because workers always receive a path and skip video encoding.
- `--animation_worker_report_directory` enables Vulkan animation worker reports. The supervisor resolves the directory to
  an absolute path and passes it only to rendering children; the supervisor and final compression process do not write
  reports. Each successful rendering process atomically writes one `atlas.animation.worker` version-1 JSON object with its
  requested device index (or `null` for automatic selection), actual preference index and UUID, half-open frame range, and
  `engine_init`, `animation_load`, `view_bind`, `export`, and `worker_total` millisecond timings. `export` covers frame
  rendering and image output; for a direct export with compression enabled, it also includes video encoding. With an empty
  directory no phase clocks are sampled and no report filesystem work occurs. `worker_total` spans the rendering worker's
  document/engine construction through export; process launch, argument validation, and report serialization are outside
  that interval.
- `--atlas_vk_multi_device_tile_worker_indices` selects devices for in-process Vulkan fixed-region interaction and
  multi-tile fixed-size capture on supported platforms. `--atlas_vk_device_index` independently selects the
  canonical engine. A Vulkan canvas samples the list once during initialization and prepends that canonical selection when
  a nonempty list omits it; a list already containing it keeps its order. The effective canvas set must contain at least two
  distinct compatible devices. Generic and headless fixed-capture setup treats the supplied list as exact. Unavailable,
  incompatible, duplicate-index, or duplicate-UUID selections are rejected without substituting a smaller set. Backend
  changes in the same open window use direct rendering and do not rebuild the pool. Interactive setup/runtime errors are
  reported and the canvas resumes canonical direct rendering. Headless scene-export selection or batch errors remain fatal.
  Linux scene export accepts exactly one `--use_gpu_devices` value for its canonical engine; headless animation uses that
  flag for separate cross-platform Vulkan process workers or Linux EGL process workers.
- At effective VLOG(1) for `zvulkantileworkerpool`, each Vulkan tile lane that exits without a lane-local exception emits
  one batch summary containing its actual preference index, rendered tile count, valid and guarded attachment pixel counts,
  and wall time. At effective VLOG(1) for `z3drenderingengine`, a successful direct or tile-worker-pool mono tiled capture
  emits `ATLAS_VULKAN_TILED_CAPTURE_FINISHED` with `route=direct|worker_pool`: `tile_phase_ms` spans route-local capture
  preparation through tiled rendering, readback, conversion, and production of the assembled CPU frame.
  `final_output_ms` covers the synchronous full-frame image save and the direct route's full-frame Y flip when required.
  Process, document, and canonical-engine initialization, tile-worker-pool construction and destruction, and benchmark
  output hashing are outside these fields. Global `--v=1` enables both summaries; matching `--vmodule` entries can enable
  them independently. Counters and clocks are skipped when their translation unit's effective verbosity is disabled.
  `--atlas_log_benchmark_render_timings` emits `ATLAS_BENCHMARK_FAST_PREVIEW_DONE` after a successful interactive
  fixed-region fast step and `ATLAS_BENCHMARK_RENDER_FINISHED ... source=vulkan_fixed_regions` when aggregate progress
  reaches completion.
Compositor Pass Graph (Vulkan)

- Offscreen only; no swapchain.
- Per frame, the Vulkan compositor executes a simple pass ordering: Background → Opaque Geometry → Transparency → Glow → Overlays.
- Background + geometry now record via a single driver (`executeCompositorPassesVulkan`), which reduces dynamic rendering begin/end churn by coalescing compatible batches.
- Image raycaster/slice are orchestrated by `Z3DImgFilter` via `ZVulkanLinearScript` and render into per-filter targets; they are intentionally kept outside the compositor pass graph (for now).
- Backend VLOG(1) counters help validate improvements: per-frame segments begun and attachments cleared vs loaded.
- Load/store policy: first writer to an attachment clears; subsequent writers load. The backend emits exactly one `beginRender`/`endRender` per frame; dynamic rendering segments only begin when attachment sets change.

Vulkan async readback (offscreen only)

- The compositor copies the final color attachment to a staging buffer for the BGRA8 display buffer.
  After the last staging copy, use `vulkanMakeReadbackCopiesHostVisible` for both image and buffer
  readbacks. Read the coherent mapping only after the submission fence signals.
- Blocking command-line exports can reuse one GPU output target per eye once the CPU owns the
  pixels. For these exports, supersampled PPLL can also reclaim the completed output under
  pressure before downsampling overwrites it. Keep the CPU buffers alternating. Interactive
  rendering and asynchronous tile workers retain separate GPU targets even at full quality.
- Use the smallest idle staging buffer that fits. Grow only one idle slot when necessary and add a slot
  only when all existing slots are occupied. Keep mappings valid across slot allocation and release them
  before destroying the buffers.
- Completion callbacks capture an immutable owner revision, render-frame token, output extent, eye, and destination identity.
  Resize, backend switch, destruction, and explicit abandonment of a submitted tile invalidate the owner revision. A
  destroyed/stale/wrong-extent/wrong-backend completion signals consumer completion without publishing; an accepted
  mapping transfers that same action to the local color buffer. The staging slot becomes reusable only after its submission
  fence is safe and its consumer has finished, in either order. A definitive pre-submit abort marks it safe and
  producer-finished before abort-aware fence waiters resume; a live consumer still retains the slot.
- Vulkan logical frames are transactional at the recording/submission boundary. Submission-owned completion callbacks,
  descriptor reset, and performance bookkeeping are armed before `queue.submit()`; after ownership transfers, the backend
  performs only noexcept ownership commits before observing completion. Recording exceptions explicitly abort and
  quarantine the logical device instead of submitting a partial command prefix. Early `beginRender()` setup rolls back an
  unpublished acquisition or performs the same definitive-unsubmitted cleanup after submission resources have been
  attached. Immediate submissions use the same sticky failure check for pre-submit recording failures. Queue-submit and
  fence-observation failures remain fatal because ownership is uncertain; Atlas does not implement graceful
  physical-device-loss recovery.
- Flags:
- VLOG(1) includes `readback_bytes_copied` and `readback_slots_in_flight` to track throughput.

### RPC: Parameter metadata (ListParams/Capabilities)

- Parameter proto now carries a single authoritative `value_schema` (google.protobuf.Struct) describing the parameter value using JSON Schema conventions.
- Enumerations should be represented via `enum` inside `value_schema`.
- Enumerated options remain (`option_names`, `option_data`), but enums should also appear in `value_schema` when applicable.
- The server populates `value_schema` via `ZParameter::valueSchema()` for all parameter types. Composite types (e.g., `3DTransform`, Camera) expose an object schema with canonical subfield names.
- Client guidance: consume `value_schema` for validation, UI hints (ranges/steps), and LLM guidance. Do not infer constraints from type strings.
- Scene.Capabilities now includes a `camera` field that lists the camera (id=0) parameters alongside `background`, `axis`, and `global` so clients/agents can discover camera schema via the same endpoint.
 - Camera validation API: `CameraValidate` accepts either:
   - paired `times[]` and `values[]` (lengths may differ; pairs are matched up to `min(len(times), len(values))`), or
   - only `times[]` with an empty `values[]`, in which case the server samples camera values from the current animation’s camera track at those times (falls back to the current camera when no animation exists).

Agent tooling dependency
- The Python agent validates parameter values with `jsonschema` (Draft 2020‑12 or Draft‑7). The CLI enforces this dependency and exits if it is missing. Install via `pip install jsonschema`.
### RPC Scope IDs and Animation Binding

- Scope IDs used by RPC parameter/timeline operations:
  - 0 = Camera
  - 1 = Background
  - 2 = Axis
  - 3 = Global/Lighting
  - ≥4 = Scene object ids
- Implementation notes:
  - These ids are defined in `src/atlas/zrpcsceneids.h` as constants (`kZRpcScopeCamera`, `kZRpcScopeBackground`, `kZRpcScopeAxis`, `kZRpcScopeGlobal`). Avoid magic numbers.
  - Camera is treated as a parameter scope (id=0) for RPC and live introspection. It is NOT represented as an `AnimationObj` entry; camera keys live in the dedicated camera track (`m_globalParaAnimations`).
  - `ValidateSceneParams` and `ApplySceneParams` require a non-empty `json_key` for all scopes, including camera (id=0). Clients should discover the canonical camera parameter key via `Capabilities`/`ListParams` (typically `"Camera 3DCamera"`).
  - In the animation model, `AnimationObj.boundId == 0` remains a sentinel for “unbound/non‑scene” and is unrelated to the camera scope.
  - Do not add an `AnimationObj` for id=0; timeline ops for camera continue to use the camera track APIs.

LLVM/Clang versioning

- On Linux, set `ATLAS_CLANG_MAJOR` to select the installed `clang-<major>` and `clang++-<major>` binaries.
  Use the same setting when building external libraries and Atlas.
- On Windows, Atlas probes `<repo>/llvm` before `C:\Program Files\LLVM` and reads the toolset version
  from `clang-cl --version`. Run [install_llvm_windows.ps1](../util/install_llvm_windows.ps1) to install LLVM locally.
