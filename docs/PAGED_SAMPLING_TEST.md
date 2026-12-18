# Check paged interpolation on a GPU driver

Run this optional check after changing a driver or when a paged image looks different after
returning to the same view. Atlas normally uses 256 steps per voxel for irregular caches and
8,192 for power-of-two caches on every driver. High precision or any cache edge above 2,048
texels selects explicit interpolation. The check never runs at startup or changes this choice.

## Run the full check

1. Record the Atlas version, OS, GPU and driver version. On GitHub, open the Atlas repository
   at the tag or commit matching the installed build. Save the raw
   [util/benchmark/qualify_paged_sampling.py](../util/benchmark/qualify_paged_sampling.py) in a
   writable folder. It uses only the Python 3.12+ standard library and creates its own synthetic
   TIFF and animations.
2. Open a terminal in that folder. Use a local desktop session on Windows or macOS. Keep Atlas
   with its installed resources, including `paged_probe.comp.spv` and `paged_probe.frag.spv` in
   `Resources/shader/vulkan/spv`. Adjust the default installation path below if necessary.

**Windows PowerShell**

```powershell
py -3.12 .\qualify_paged_sampling.py --atlas-path "$env:ProgramFiles\fenglab\Atlas\Atlas.exe"
```

**Linux**

```sh
python3 qualify_paged_sampling.py --atlas-path /opt/fenglab/Atlas.AppDir/Atlas
```

**macOS**

```sh
python3 qualify_paged_sampling.py --atlas-path /Applications/fenglab/Atlas.app
```

One invocation checks OpenGL and Vulkan separately. On multi-GPU systems, add
`--expect-device "RTX 4090"` using a substring of your GPU name. Check the selected devices in
`summary.json`. Vulkan (`--vk-device-index`) and Linux OpenGL (`--egl-device-index`) default to
index 0 and may enumerate devices differently. Linux uses Qt's offscreen plugin and needs EGL
device enumeration for OpenGL. Windows and macOS use the system-selected OpenGL adapter.

Use `--backend opengl` or `--backend vulkan` to isolate one backend. Each selected backend runs
the entire check. Use `--out NAME` for a fresh directory and sibling ZIP, or accept the timestamped
default. `--timeout` sets the time limit in seconds for each Atlas process (default 300).

## What must pass

- **Relocation sweep.** For 96 R8 texture shapes, the probe compares 31,233 sample pairs per
  method at the first and last slots. The values must match bit for bit for explicit interpolation,
  256 steps on every shape and 8,192 steps on power-of-two shapes. The 8,192-step irregular cases
  measure sensitivity. Either zero or nonzero changes are valid there. Invalid samples or failed
  known-value controls fail any case.
- **Revision 2 checks.** Both APIs run a fragment shader. Vulkan uses the production bindless texture
  table and repeats the check in compute. Ten shapes cover 1,920, 1,984 and 2,048 along each axis
  plus a mixed 192 × 320 × 128 layout. The probe compares the first slot with the middle and last
  slots at grid points, midpoints and adjacent floats. Unique markers check the slot addresses.
  Linear response must agree with the reference within one R8 code. Relocation still requires
  bitwise equality on the required cases.
- **Ten application exports per backend.** The script renders a volume with a green slice in
  two brick discovery orders, then a volume alone and a plane. Each runs in normal and high
  precision on a 1,280 × 768 × 256 cache. A ninth export switches precision off → on → off.
  The tenth exercises eviction on a 2,048 × 256 × 256 cache. The script checks shader selection, paging,
  repeatable images within each mode and successful process exit. Close peaks can produce different
  depths between modes even when both are repeatable.

`--validation` requires installed Vulkan validation layers for the probe and correctness exports.
`--timing` adds four 6,144 × 768 runs per backend in normal, high, high, normal order with validation
off. Each median excludes the first two of nine frames. Check for additional brick loads before
comparing frame durations. These times include CPU work.

## Interpret the results

Check the exit status and `summary.json`. A failed stage or timeout returns a nonzero status.
The ZIP contains the summary, probe reports, script, distinct PNGs and `SHA256SUMS`. The original
frames, commands, `atlas.log` and `console.log` stay in the local directory. Review the ZIP before
sharing. Nothing is uploaded automatically.

For a numerical failure, verify `gitVersion` and `device` in `<backend>/probe/report.json`.
Identify the stage (`cases`, `fragmentScreen` or Vulkan's `computeScreen`), extent and
`stepsPerVoxel`. Repeat with the same build and device. Compare the required cases with explicit
interpolation and, if possible, a known-good driver. Keep both ZIPs. Differences in hashes across
GPUs, APIs or shader stages alone do not establish a relocation failure.

The [five-GPU results](VULKAN_RENDERING_ROADMAP.md#3-bound-memory-and-feedback-bandwidth)
support the default. A reproducible failure can justify an exception scoped to the affected
driver. If the 256-step grid fails and explicit interpolation passes, use **High-precision paged
interpolation** for the affected image while investigating.

## Isolate the numerical probe

The script launches this diagnostic once per backend. To investigate one report directly, run
the Atlas executable with the following arguments, choosing `opengl` or `vulkan` and fresh paths.

```sh
Atlas --atlas_default_render_backend=vulkan --atlas_run_paged_sampling_probe \
  --atlas_paged_sampling_report=probe.json --atlas_diagnostic_log=probe.log
```

The report is required. The log is optional. Probe mode and diagnostic logging each skip
`user_settings_flagfile.txt` and leave ordinary Atlas logs alone. On headless Linux add
`-platform offscreen`. The probe runs separately from exports and schema dumps. Use the script
for the application exports and full verdict.
