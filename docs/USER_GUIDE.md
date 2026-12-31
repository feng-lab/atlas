Atlas User Guide
================
<!-- > 📸 **Screenshot to add:** Application splash or title screen that introduces Atlas. Include version number in the window title.-->

## Table of Contents
- [1. Introduction](#1-introduction)
  - [1.1 What Atlas Does](#11-what-atlas-does)
  - [1.2 System Requirements](#12-system-requirements)
  - [1.3 Supported Data Types](#13-supported-data-types)
  - [1.4 How This Guide Is Organized](#14-how-this-guide-is-organized)
- [2. Getting Atlas Ready](#2-getting-atlas-ready)
  - [2.1 Building or Installing](#21-building-or-installing)
  - [2.2 First Launch Checklist](#22-first-launch-checklist)
  - [2.3 Understanding the Atlas File Layout](#23-understanding-the-atlas-file-layout)
- [3. Guided Tour of the Interface](#3-guided-tour-of-the-interface)
  - [3.1 2D Main Window at a Glance](#31-2d-main-window-at-a-glance)
  - [3.2 Menus in Detail](#32-menus-in-detail)
  - [3.3 Toolbars and Quick Controls](#33-toolbars-and-quick-controls)
  - [3.4 Dock Widgets](#34-dock-widgets)
  - [3.5 Status Bar and Notifications](#35-status-bar-and-notifications)
  - [3.6 Customizing Your Workspace](#36-customizing-your-workspace)
- [4. Working with Data Objects](#4-working-with-data-objects)
  - [4.1 The Object Lifecycle](#41-the-object-lifecycle)
  - [4.2 Images](#42-images)
  - [4.3 Region of Interest (ROI) Masks](#43-region-of-interest-roi-masks)
  - [4.4 Region Annotations](#44-region-annotations)
  - [4.5 Puncta Sets](#45-puncta-sets)
  - [4.6 SWC Trees](#46-swc-trees)
  - [4.7 Meshes](#47-meshes)
  - [4.8 SVG Overlays](#48-svg-overlays)
  - [4.9 2D Animations](#49-2d-animations)
  - [4.10 3D Animations](#410-3d-animations)
  - [4.11 Alias Objects](#411-alias-objects)
- [5. 2D Workspace Skills](#5-2d-workspace-skills)
  - [5.1 Navigation Fundamentals](#51-navigation-fundamentals)
  - [5.2 View Styles and Slicing](#52-view-styles-and-slicing)
  - [5.3 ROI Authoring Tools](#53-roi-authoring-tools)
  - [5.4 Selection, Copy, and Paste](#54-selection-copy-and-paste)
  - [5.5 The Edit and Output Dock](#55-the-edit-and-output-dock)
  - [5.6 Logging View Changes](#56-logging-view-changes)
  - [5.7 Interactive Tracing](#57-interactive-tracing)
  - [5.8 Automatic Tracing and Background Tasks](#58-automatic-tracing-and-background-tasks)
- [6. 3D Workspace Skills](#6-3d-workspace-skills)
  - [6.1 Opening and Reusing the 3D Window](#61-opening-and-reusing-the-3d-window)
  - [6.2 Camera Navigation](#62-camera-navigation)
  - [6.3 Object View Settings in 3D](#63-object-view-settings-in-3d)
  - [6.4 Global View Settings in 3D](#64-global-view-settings-in-3d)
  - [6.5 Background, Axis, and Shortcuts Reference](#65-background-axis-and-shortcuts-reference)
  - [6.6 The Progress Toolbar and Rendering Queue](#66-the-progress-toolbar-and-rendering-queue)
  - [6.7 Optional Vulkan Multi-Device Rendering](#67-optional-vulkan-multi-device-rendering)
- [7. Scene Management](#7-scene-management)
  - [7.1 Saving Your Workspace](#71-saving-your-workspace)
  - [7.2 Loading Scenes Step by Step](#72-loading-scenes-step-by-step)
  - [7.3 Troubleshooting Scene Loads](#73-troubleshooting-scene-loads)
- [8. Capture and Export](#8-capture-and-export)
  - [8.1 2D Screenshots](#81-2d-screenshots)
  - [8.2 3D Screenshots](#82-3d-screenshots)
  - [8.3 3D Animation Export in the GUI](#83-3d-animation-export-in-the-gui)
  - [8.4 Headless 3D Animation Export](#84-headless-3d-animation-export)
  - [8.5 Headless 3D Scene Export](#85-headless-3d-scene-export)
- [9. Workflow Recipes](#9-workflow-recipes)
  - [9.1 Explore a New Dataset](#91-explore-a-new-dataset)
  - [9.2 Create and Refine ROIs with a Mask Image](#92-create-and-refine-rois-with-a-mask-image)
  - [9.3 Build a 3D Animation for Presentation](#93-build-a-3d-animation-for-presentation)
  - [9.4 Generate High-Resolution Stereo Captures](#94-generate-high-resolution-stereo-captures)
  - [9.5 Batch Export Animations via CLI](#95-batch-export-animations-via-cli)
- [10. Configuration, Logs, and Maintenance](#10-configuration-logs-and-maintenance)
  - [10.1 Configure via Flag File](#101-configure-via-flag-file)
  - [10.2 Log Files and Diagnostics](#102-log-files-and-diagnostics)
  - [10.3 Updating and Multiple Instances](#103-updating-and-multiple-instances)
- [11. Troubleshooting and FAQ](#11-troubleshooting-and-faq)
  - [11.1 Common Errors and Fixes](#111-common-errors-and-fixes)
  - [11.2 Performance Tuning](#112-performance-tuning)
  - [11.3 Rendering Quality Tips](#113-rendering-quality-tips)
- [12. Reference Appendix](#12-reference-appendix)
  - [12.1 Keyboard and Mouse Shortcuts](#121-keyboard-and-mouse-shortcuts)
  - [12.2 Command-Line Flags](#122-command-line-flags)
  - [12.3 File Format Support at a Glance](#123-file-format-support-at-a-glance)
  - [12.4 Glossary](#124-glossary)

---

## 1. Introduction

### 1.1 What Atlas Does
Atlas is a multi-modal visualization and analysis environment designed for large 2D and 3D datasets. The application combines:

- High-performance volume rendering for large image stacks.
- Interactive editing and inspection tools for meshes, neuronal skeletons (SWC), puncta, ROI masks, and SVG overlays.
- Dedicated 2D and 3D workspaces that stay synchronized, so you can inspect and edit the same data in either view.
- Scene persistence (`*.scene`) and animation timelines (`*.animation3d` and 2D counterparts) for reproducible visual storytelling.
- GPU-accelerated rendering (OpenGL or Vulkan backends) with CLI automation for headless exports.

Atlas is crafted to handle entire imaging pipelines, from loading raw data to producing publishable figures and videos.

### 1.2 System Requirements

- **Hardware**: A modern CPU and a GPU with Vulkan 1.3 or OpenGL 3.3 support and up-to-date graphics drivers. For large volumes, favor GPUs with ≥8 GB VRAM.
- **RAM**: At least 16 GB is recommended for large multi-channel stacks.
- **Storage**: Scenes reference the original data rather than copying it, but high-resolution exports can consume significant disk space. Reserve space for temporary frames.
- **Operating systems**: macOS, Windows, and Linux builds are supported. Some features (desktop entry creation, EGL flags) are platform-specific.

### 1.3 Supported Data Types

Atlas organizes data by object type so each kind of content has the right loading, editing, and export tools. For a
more complete extension list, see [File Format Support at a Glance](#123-file-format-support-at-a-glance).

| Object Type | Examples | Notes |
| --- | --- | --- |
| Images | Microscopy volumes, image sequences, Neuroglancer volumes, general 2D images | Multi-channel, multi-timepoint volumes supported. Native TIFF and OME-TIFF support efficient large-image loading and export, including pyramidal OME-TIFF overviews. Bio-Formats-backed files outside native support load through the bundled Java sidecar when the Bio-Formats jars are installed. |
| ROI Masks | Atlas ROI files, masks, label images | Accepts Atlas-generated ROI files or converts mask images into editable ROIs. |
| Region Annotations | Region files, JSON, label images | Handles labeled regions and can import or export label images. |
| Puncta Sets | Atlas puncta, marker files, point tables | Stores point-based annotations such as synaptic puncta with undo support. |
| SWC Trees | SWC, extended SWC, JSON skeletons | Manages neuronal tree structures with per-node attributes. |
| Meshes | OBJ, PLY, STL, OFF, VTK, GIfTI | Calculates common surface and volume measurements on load. |
| SVG Overlays | Vector overlays | Overlays vector graphics such as outlines and labels. |
| 2D Animations | 2D animation timelines | Timeline for 2D view parameters. |
| 3D Animations | 3D animation timelines | Timeline for 3D parameters and camera paths. |

<!-- > 📸 **Screenshot to add:** A collage showing different supported object types loaded into the Objects Manager.-->
![Atlas object types loaded in the Objects Manager](images/zuhe.png)

### 1.4 How This Guide Is Organized

Sections 2–6 walk through setup and the interface. Sections 7–10 cover everyday tasks and advanced workflows. Sections 11 and 12 provide troubleshooting and reference material. Each hands-on section provides step-by-step instructions, and you will find screenshot placeholders wherever a visual aid is helpful. Replace those placeholders with actual screen captures when documenting your deployment.

---

## 2. Getting Atlas Ready

### 2.1 Building or Installing

1. **Clone the repository** (or obtain binaries if your organization provides them).
2. **Follow `readme.md`** for platform-specific build instructions. Typical steps include configuring CMake, building Atlas, and installing any required runtime components.
3. **Install runtime dependencies** such as Qt libraries and OpenGL/Vulkan drivers. Verify GPU driver updates before launching.
4. **Run the application** through the provided launcher or by executing the Atlas application directly:
   ```bash
   ./build/atlas
   ```
5. **Optional: create a desktop shortcut** using the Help menu once Atlas is running (Linux only).

### 2.2 First Launch Checklist

Perform the following steps the first time you open Atlas:

1. **Start Atlas**. The 2D main window appears.
2. **Open the 3D window** via **View → Open 3D Window**. Atlas tries Vulkan by default and falls back to OpenGL if it cannot initialize a Vulkan device.
3. **Check the renderer** in the 3D view's **Render Backend** setting. Atlas keeps your saved preference. To change it for future sessions, go to **Settings → Rendering → Default 3D render backend**.
4. **Open the Shortcuts reference** from **Help → Shortcuts** and skim the navigation shortcuts. In both the 2D and 3D windows, this opens the User Guide directly to the keyboard-and-mouse shortcuts section.
5. **Open Settings...** if you want to customize runtime defaults: **Edit → Settings...** opens the structured settings editor and creates `user_settings_flagfile.txt` when you save for the first time. On macOS, the same action may appear in the standard application menu instead of Edit. Use the dialog’s **Edit Config Flag File...** button if you prefer to work directly in a text editor.
6. **Set your default working folders** by loading an image to seed the recent-files list and default directory history.

### 2.3 Understanding the Atlas File Layout

Atlas keeps runtime files in a few key locations:

- **Installation directory**: contains the executable and bundled application resources.
- **Log directory**: runtime logs, including 3D engine diagnostics.
- **Disk cache** stores reusable downloads, previews and image regions. After an update, Atlas may rebuild a cache on first use. Opening a dataset can take longer that first time, and remote data may need to download again.
- **Config directory**: user settings, the saved `user_settings_flagfile.txt`, and animation defaults.
- **Scene files** (`*.scene`): stored wherever you save them; contain the saved workspace state and view settings.
- **Animation files** (`*.animation3d`, `*.animation2d`): saved alongside your data or in project folders.

<!-- > 📸 **Screenshot to add:** Finder/Explorer window showing config and log directories after first launch. -->
![Atlas log and config folders](images/logfolder.png)
---

## 3. Guided Tour of the Interface

### 3.1 2D Main Window at a Glance

<!-- > 📸 **Screenshot to add:** The main window with each labeled region (Menus, Toolbars, Objects Manager, 2D View, Docks). -->
![Atlas main window layout](images/labeled_region.png)

Key regions:

1. **Menu bar** (top): global commands grouped by theme (File, Edit, View, Animation, Window, Help).
2. **Toolbars** (top rows): quick access to open, save, zoom, view mode toggles, ROI tools, and shortcuts.
3. **Objects Manager** (right dock): tree of all loaded objects with visibility and lock controls.
4. **Central 2D View**: renders images and overlays; responds to navigation and editing gestures.
5. **Dock widgets** (right, bottom, and floating): object and global view settings, detailed metadata, capture panels, and edit widgets.
6. **Status bar** (bottom): short messages like “Ready” or “scene saved as ...”.

### 3.2 Menus in Detail

Below is an expanded description of each menu. Some menu items appear only when the relevant object types are loaded.

#### File

1. **Open...** – prompts for `.scene` files; loads entire workspaces.
2. **Save** – saves all modified objects back to their original source files when the format supports writing.
3. **Save As...** – saves selected objects to new filenames.
4. **Load Scene... / Save Scene...** – persistent workspace import/export.
5. **Type-specific actions** – one cluster per data type, including `Load Image...`, `Import Sequence Images...`, `Load ROI...`, `Load Mesh...`, and related cleanup actions such as `Remove All <Type>`.
6. **Recent files** – up to nine entries for quick reopening.
7. **Close** – closes the 2D window (prompts to save unsaved objects).
8. **Exit** – quits Atlas entirely.

#### Edit

1. **Undo / Redo** – applies to the active editor or selected object when that content supports undo history.
2. **Copy / Paste** – operate on 2D selections, ROI shapes, or annotation data depending on current tool.
3. **Settings...** – opens the structured runtime-settings editor for the curated Abseil flag subset. On macOS, this may appear in the standard application menu instead of Edit.

#### View

1. **Zoom In / Zoom Out** – navigational shortcuts.
2. **Fit Into Window** – resizes the viewport to fit all visible data.
3. **Normal View / Maximum Z Projection / Montage View** – toggles among slice views.
4. **Theme** – switches the application appearance between **System**, **Light**, and **Dark** immediately.
5. **Open 3D Window** – launches or raises the synced 3D window.
6. **Screenshot** – opens the Capture dock.

#### Animation

1. **Make 2D Animation** – seeds a 2D timeline from the current state.
2. **Change Animation Settings...** – adjusts global animation defaults.

#### Window

- Toggle all dock widgets. If a dock is closed, use this menu to bring it back.

#### Help

1. **About Atlas / About Qt** – application and Qt version info.
2. **Check for Updates** – launches Qt’s MaintenanceTool.
3. **Shortcuts** – opens the User Guide directly to the keyboard and mouse shortcuts reference.
4. **Create Desktop Entry** (Linux) – writes a `.desktop` file under `~/.local/share/applications`.
5. **Open Log Folder / Open Disk Cache Folder** – opens those directories in the OS file browser.

### 3.3 Toolbars and Quick Controls

Toolbars mirror frequently used menu actions:

- **File Toolbar** – Open, Save.
- **Edit Toolbar** – Undo, Redo.
- **View Toolbar** – Zoom controls, the current scale display, view style toggles, a 3D window shortcut, and screenshot access.
- **Drag Mode Toolbar** – toggles between Scroll Hand Drag and Rubber Band Drag; integrates ROI sculpting actions (spline, polygon, rectangle, ellipse, cut).
- **ROI Toolbar** – drop-down ROI tool selector plus ROI mode switch (RegionAnnotation vs ROI).
- **Shortcuts Toolbar** – quick access to the shortcuts reference in the User Guide.

Toolbars can be rearranged or floated like standard application toolbars. Right-click a toolbar area to toggle visibility.

### 3.4 Dock Widgets

Dock widgets provide specialized interfaces. You can anchor them to any side, tabify related docks, or float them.

- **Objects Manager** – lists objects with eye icons (visibility) and lock icons. Supports multi-selection, context menu operations, and Delete/Backspace removal.
- **Object View Setting** – per-object controls such as channel visibility, transfer functions, transforms, and bounding box styling.
- **Global View Setting** – controls for global plane cuts, camera defaults, fog, transparency mode, lighting and stereo parameters.
- **Object Detailed Info** – read-only metadata such as voxel sizes, mesh statistics, and ROI metrics.
- **Capture** – controls for saving 2D output.
- **Edit and Output** – hosts a tab per active editor, such as ROI editing, animation timelines, or puncta detection. It also contains a persistent “Log Output” tab for system logs.

<!-- > 📸 **Screenshot to add:** Objects Manager context menu showing Show/Hide, Lock/Unlock, Save, Save As, Make Alias.-->
![Objects Manager context menu](images/objects-manager-context-menu.png)

### 3.5 Status Bar and Notifications

- Displays the latest action result (“Ready”, “scene saved as ...”).
- Long-running operations (e.g., 3D export) also update the 3D window’s progress bar.
- Log output is available in the Edit and Output dock’s log tab for detailed investigation.

### 3.6 Customizing Your Workspace

1. Resize docks and arrange toolbars to fit your workflow. Atlas remembers your workspace layout between launches.
2. Tabify related docks (e.g., Object View Setting and Global View Setting) to save space.
3. Float the Capture dock or keep the Shortcuts reference dialog open on a secondary monitor if desired.
4. If you have multiple monitors, drag the 3D window to a dedicated display and Atlas will remember the position (3D window geometry is saved separately).

---

## 4. Working with Data Objects

### 4.1 The Object Lifecycle

1. **Load** – Use the File menu, drag and drop, or format-specific import actions to bring data into Atlas. Loaded items appear in the Objects Manager.
2. **Inspect** – Select the object to switch the Object View Setting and Detailed Info docks to the relevant controls.
3. **Edit** – For editable objects, double-click or use context actions to open editors in the Edit and Output dock.
4. **Save** – Use context menu → Save, or global Save (`Ctrl/Cmd+S`) to write your changes back to disk.
5. **Remove** – Delete keys or context menu → Remove. Scene saves do not include removed objects.
6. **Alias** – Create aliases for alternative views without duplicating data.

Tip: Atlas may keep a few built-in scene helpers, such as the 3D background and axis, separate from your loaded data so the object list stays focused on user content.

### 4.2 Images

Open a Vaa3D stack (`.v3dpbd` or `.v3draw`) with **File → Load Image...**.
To open the images and their neuron tracings together, choose **File → Load Vaa3D Project...**
and select the `.ano` file. Atlas loads each linked image and SWC once and reports any links
it could not open. If an absolute path has moved, Atlas checks for a matching file beside
the project. Check voxel spacing before measuring distances. V3DPBD does not store it.

Steps to load and manage images:

1. **Load local images**
   1. Choose **File → Load Image...**.
   2. Select one or more image files. Atlas supports multi-selection.
   3. Confirm. Each image becomes a new object in the manager.
   4. Alternative (fast): **drag and drop** files or a folder onto the 2D window.
      - Dropping a **folder is non-recursive**: Atlas expands it to the regular files directly inside the folder (subfolders are ignored; symlinks are skipped).
      - Atlas attempts to load each file. Unsupported or unreadable files are skipped, and Atlas shows a warning/error list at the end (it still loads the files that succeeded).
      - Performance note: loading a very large folder can take a while and may create many objects. If the folder is huge, consider moving only the relevant files into a smaller folder (or use **File → Import Sequence Images...** for image stacks).
2. **Load Neuroglancer (Precomputed)**
   1. Choose **File → Load Neuroglancer (Precomputed)...**.
   2. Enter a dataset URL (root or `.../info`). Supported schemes: `precomputed://`, `gs://`, `s3://`, `http://`, `https://`. (Note: Neuroglancer viewer state `.json` URLs are not dataset roots; use **File → Load Neuroglancer (State JSON)...** for share links / state JSON.)
      - Public `gs://` and `s3://` buckets work anonymously. For private S3 buckets, Atlas follows the standard AWS credential/config chain. `--atlas_s3_profile` selects the AWS profile; empty uses `AWS_PROFILE`, then `default`. Standard AWS environment variables such as `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`, `AWS_REGION`, and `AWS_ENDPOINT_URL_S3` take precedence over profile/config values. The selected AWS profile/config provides region, endpoint URL, service-specific S3 endpoint URL, and `s3.addressing_style`; `AWS_CONFIG_FILE` and `AWS_SHARED_CREDENTIALS_FILE` select the standard AWS config/credentials file locations. For private GCS buckets, set `--atlas_gcs_bearer_token_file=/path/to/token`.
      - `--atlas_s3_auth=auto` and `--atlas_gcs_auth=auto` are the mixed public/private defaults. The policy is process-wide: Atlas uses credentials for provider roots when the AWS credential chain provides S3 credentials or the configured GCS token file provides a token, and reads anonymously when credentials are unavailable. Public buckets generally accept signed reads as well as anonymous reads. Use `required` when a private bucket should fail immediately if credentials are missing. Use `anonymous` for public-bucket debugging or sessions where all provider reads should stay anonymous. Scene files and Neuroglancer history store dataset URLs; credential material stays in AWS files/environment variables or the configured GCS token file.
   3. Use the **History** tab to re-open previously loaded datasets; optionally assign friendly names (editable in the dialog).
   4. Use the **Examples** tab for a small built-in list of public datasets.
   5. The history is stored in the user config folder as `neuroglancer_precomputed_history.json` (open **Edit → Settings...**, then use **Open Config Folder**).
   6. Current limitations: read-only dataset. Supported chunk encodings are `raw`, `jpeg` (uint8, 1 or 3 channels), `png` (unsigned 1–2 bytes/voxel, 1–4 channels), `compresso` (unsigned 1/2/4/8 bytes/voxel, 1 channel), and `compressed_segmentation` (uint32/uint64 segmentation). Sharded volumes require an HTTP server that supports `Range` requests.
   7. Segmentation datasets (`type=segmentation`) default to **Voxel Display → Segmentation Labels** (stable pseudo‑random colors per label ID). You can switch back to intensity rendering via the Object View Setting dock.
   8. For segmentation datasets, Atlas also supports optional Neuroglancer metadata and derived objects:
      - **Segment Properties**: if the dataset has a `segment_properties/` directory, Atlas can load and browse it from the 2D slice view (right‑click) via **Show Neuroglancer Segment Properties…**. Some public datasets do not provide this metadata.
        - When segment properties are loaded, Atlas augments hover readouts (status bar) with the segment’s **Label** and **Description** (when available).
      - **Meshes and Skeletons**: Atlas can import Neuroglancer segmentation-derived geometry as normal Atlas objects:
        - **Meshes** (`mesh/`) load as regular mesh objects.
        - **Skeletons/Graphs** (`skeletons/`) load as regular skeleton-style objects.
        - **Source configuration (per dataset)**:
          - If the dataset’s `info` declares `mesh` and/or `skeletons`, Atlas uses those automatically.
          - If not, configure sources in **Object View Setting → Neuroglancer Sources** for that segmentation object:
            - **Set Mesh Source Override…**
            - **Set Skeleton Source Override…**
            - Values can be an absolute URL (e.g. `precomputed://…`, `gs://…`, `s3://…`, `https://…`) or a relative path resolved against the segmentation root.
          - These overrides are saved in `.scene` files and restored on load.
        - Once a source is configured, import from the **2D slice view** (right‑click) using:
          - **Copy Neuroglancer Segment ID Under Cursor**
          - **Load Neuroglancer Mesh for Segment Under Cursor**
          - **Load Neuroglancer Mesh for Segment ID…** (manual ID entry; clipboard auto‑prefill if it contains a single uint64)
          - **Load Neuroglancer Meshes for Segment IDs from Clipboard…**
            - If the clipboard contains a Neuroglancer share link / state JSON for the same segmentation dataset, Atlas parses the segmentation layer `segments` state first, updates already-loaded mesh visibility to match Neuroglancer (`!id` becomes hidden), and loads any missing visible meshes.
            - Otherwise Atlas falls back to extracting base-10 segment IDs from the clipboard text, de-duplicates them, and loads them.
          - **Load Neuroglancer Meshes for Visible Segments (cached)…** (collects segment IDs from cached tiles in the current viewport *at the target LOD for the current zoom*; coarse fallback tiles are ignored. ID 0 is treated as background and ignored.)
          - **Load Neuroglancer Meshes for All Segments (segment_properties)…** (can be very slow and memory heavy)
          - **Load Neuroglancer Skeleton for Segment Under Cursor**
          - **Load Neuroglancer Skeleton for Segment ID…**
          - **Load Neuroglancer Skeletons for Segment IDs from Clipboard…**
          - **Load Neuroglancer Skeletons for Visible Segments (cached)…**
          - **Load Neuroglancer Skeletons for All Segments (segment_properties)…**
        - Mesh import is progressive:
          - Atlas loads a coarse mesh first so the object appears quickly.
          - For Neuroglancer multiscale meshes (`neuroglancer_multilod_draco`), the 3D view then refines only the visible parts of the mesh based on the current camera and viewport instead of replacing the whole object with a single finest-resolution mesh.
          - While you are actively orbiting/panning/zooming, Atlas favors coarser visible chunks to keep interaction responsive; after motion settles, it fills in finer visible chunks automatically.
          - Moving to a different part of the object can therefore change the drawn mesh detail again. This is expected and is how Atlas now keeps large EM segment meshes interactive.
          - For screenshots and animations, Atlas chooses mesh detail for the full output view. If a required mesh fragment is unavailable, Atlas stops before saving the affected frame. Restore access to the data and retry.
          - If you later save/export that mesh as a standalone mesh file, Atlas materializes the finest available geometry into the exported object.
        - Note: these actions only pick IDs from already visible/cached tiles and will not trigger additional chunk downloads just to resolve a segment ID. If multiple segmentation layers are visible, Atlas uses the top-most layer (highest view precedence) under the cursor (and for dataset‑scoped actions, the top-most visible segmentation layer).
      - **Annotations** (precomputed annotations collections) load as point annotations for `POINT` / `ELLIPSOID` data or line-based annotations for `LINE` / `POLYLINE` data:
        - Unlike meshes/skeletons, annotation datasets are separate roots and are not discoverable from the segmentation `info` by default.
        - Configure the dataset link in **Object View Setting → Neuroglancer Sources** on the segmentation object:
          - **Set Annotations Source Override…** (absolute URL or relative path resolved against the segmentation root).
        - Once configured, import from the **2D slice view** (right‑click) using:
          - **Load Neuroglancer Annotations for Segment Under Cursor** (uses the relationship index; requires a cached segment ID)
          - **Load Neuroglancer Annotations for Segment ID…** (manual segment/object ID entry)
          - **Load Neuroglancer Annotations in View (spatial index)…** (queries the current viewport region at the current slice; does not require a segment ID)
        - Spatial-index loads run as background tasks, progressively add puncta/line geometry as batches arrive, and can be cancelled from the Tasks panel. If you cancel after some batches already loaded, Atlas keeps the partial results that were already added.
        - Ellipsoid annotations preserve anisotropic radii and render as true ellipsoids in 3D.
   9. If a remote dataset behaves differently across platforms or crashes in one HTTP stack, restart Atlas with `--atlas_http_backend=curl` or `--atlas_http_backend=proxygen` and compare behavior.
   10. If HTTPS requests fail with certificate/CA errors, run Atlas with `--atlas_http_ca_bundle=/path/to/cert.pem`. On Windows, Atlas uses `--atlas_http_windows_trust_source=auto|windows_store|bundled_pem` to choose between exported Windows trust and a PEM bundle such as the packaged `curl-ca-bundle.crt`. On macOS, the curl backend prefers the native/default trust path by default.
   11. System-proxy support is backend-specific. `--atlas_http_backend=proxygen` supports only plain HTTP proxies without credentials. `--atlas_http_backend=curl` additionally supports SOCKS5 proxies and proxy credentials returned by the OS proxy settings. If Atlas reports an unsupported system proxy, switch backends before assuming the dataset itself is the problem. Use `--atlas_http_proxy_strategy=no_proxy` only if direct access is actually allowed in your environment.
   12. Optional: enable the persistent HTTP disk cache to speed up repeated Neuroglancer sessions (and reduce duplicated downloads):
       - `--atlas_disk_cache_http_max_bytes=<N>` (default 20 GiB; set to 0 to disable; tune e.g. 10–50 GiB depending on disk space)
       - `--atlas_disk_cache_http_async_max_pending_bytes=<N>` (min 256 MiB; bounds queued background cache writes; when full, writes are dropped on a best-effort basis)
       - `--atlas_disk_cache_dir=<path>` (optional override; default is auto-chosen Atlas cache/config directory)
       - The cache is stored in a single database file at `<dir>/atlas_disk_cache_v1/http.sqlite`.
       - Signed private S3/GCS reads use separate credential-scope cache partitions, so anonymous/public bytes and private-user bytes for the same object URL are not reused across identities.
       - Multiple Atlas instances can share the same disk cache; under heavy write contention, cache writes may be dropped (best-effort).
   13. Optional: enable the persistent image-region disk cache to persist computed full-resolution blocks for file-backed datasets:
       - `--atlas_disk_cache_imgregion_max_bytes=<N>` (default 20 GiB; set to 0 to disable; tune depending on disk space)
       - `--atlas_disk_cache_imgregion_async_max_pending_bytes=<N>` (min 256 MiB; bounds queued background cache writes; when full, writes are dropped on a best-effort basis)
       - `--atlas_disk_cache_dir=<path>` (shared root with the HTTP cache; defaults to an auto-chosen Atlas cache/config directory)
       - The cache is stored in a single database file at `<dir>/atlas_disk_cache_v1/imgregion.sqlite`.
       - Multiple Atlas instances can share the same disk cache; under heavy write contention, cache writes may be dropped (best-effort).
   14. Optional: enable the persistent image-preview disk cache to persist the downsampled 3D “fast preview” volume for file-backed datasets:
       - `--atlas_disk_cache_imgpreview_max_bytes=<N>` (default 5 GiB; set to 0 to disable; tune depending on disk space)
       - `--atlas_disk_cache_imgpreview_async_max_pending_bytes=<N>` (min 256 MiB; bounds queued background cache writes; when full, writes are dropped on a best-effort basis)
       - `--atlas_disk_cache_dir=<path>` (shared root with the other disk caches; defaults to an auto-chosen Atlas cache/config directory)
       - The cache is stored in a single database file at `<dir>/atlas_disk_cache_v1/imgpreview.sqlite`.
       - This cache is file-backed only (not Neuroglancer) and is best-effort.
   15. Advanced SQLite tuning for the persistent disk caches:
       - `--atlas_disk_cache_sqlite_reader_cache_bytes=<N>` and `--atlas_disk_cache_sqlite_writer_cache_bytes=<N>` tune SQLite's in-process pager cache per read-only or writer connection.
       - `--atlas_disk_cache_sqlite_mmap_bytes=<N>` tunes SQLite memory-mapped I/O (`0` disables mmap).
       - `--atlas_disk_cache_sqlite_touch_min_interval_seconds=<N>` reduces how often read hits update the persistent LRU timestamp; larger values reduce background write churn for read-heavy workloads.
       - `--atlas_disk_cache_sqlite_journal_size_limit_bytes=<N>` caps the SQLite WAL size left behind after checkpoints (`-1` leaves SQLite's default behavior).
       - `--atlas_disk_cache_sqlite_page_size=<N>` changes SQLite page size for newly created cache DBs only. Delete the existing `http.sqlite`, `imgregion.sqlite`, and/or `imgpreview.sqlite` files if you want a new page size to take effect.
3. **Load Neuroglancer (State JSON)**
   1. Choose **File → Load Neuroglancer (State JSON)...**.
   2. Paste one of:
      - a Neuroglancer share link (contains `#!{...}`), or
      - a URL to a state `.json` file, or
      - raw state JSON text.
   3. Atlas opens only the supported layer types (**image** and **segmentation**) that reference a Neuroglancer precomputed volume source. This includes direct `precomputed://...` roots and datasource URLs such as `s3://...|neuroglancer-precomputed:`. Unsupported layer types are ignored (Atlas will show a warning list at the end if anything was skipped).
      - The same S3/GCS credential behavior used by **Load Neuroglancer (Precomputed)** applies when state JSON references private cloud-backed datasets.
   4. If the state contains annotation layers linked to a segmentation layer, Atlas does not create annotation objects yet, but it will use that information to configure the segmentation dataset’s **Annotations Source Override** (so the existing right‑click import actions can work without additional URL prompting).
   5. Any datasets opened from the state are recorded into the same history list used by **Load Neuroglancer (Precomputed)**.
4. **Import sequences** – use **File → Import Sequence Images...** to select an ordered set of images. Atlas stacks the frames into a volume.
5. **View settings** – with the image selected, the Object View Setting dock exposes channel toggles, color maps, and transfer functions. Modify per alias if needed.
6. **Full resolution rendering** – in 3D, enable Full Resolution in Object View Setting when you require high-quality output. Monitor GPU memory usage and progress logs.
7. **Save** – Atlas saves back to the original path when possible. If the format does not support writing, or the image was imported as a sequence, use **Save As...** (`Ctrl/Cmd+Shift+S`) to choose a new format.
8. **Advanced processing** – Access via the document menu or object context menu:
   - **Stitch Images...** – run the image stitching dialog for tiled data.
   - **Align Sections...** – align serial sections.
   - **Correct Chromatic Shift...** – adjust channel misalignment.
   - **Binarize...** – threshold-binarize a selected channel into a binary (0/1) mask image.
   - **Subtract Background...** – subtract background intensity from a selected channel (neuTube-style).
   - **Subtract Background (Adaptive)...** – subtract background using adaptive neighborhood sampling (neuTube-style).
   - **Enhance Line...** – enhance line-like structures in a selected channel (neuTube-style).
   - When a processing dialog auto-suggests output filenames from the input name, Atlas now checks for existing files first and appends a local timestamp such as `202601101630` when needed to avoid overwriting prior results.

<!-- > 📸 **Screenshot to add:** Object View Setting dock for an image showing channel controls.-->
![Image channel controls in the Object View Setting dock](images/channel_control.png)

### 4.3 Region of Interest (ROI) Masks

1. **Load ROI files** – **File → Load ROI...** and select Atlas `.nimroi` files.
2. **Import mask image** – **File → Import Mask Image...** converts a mask image into atlas-editable ROI(s). The import
   dialog lets you choose adaptive spline, sampled spline, or polygon output; set the boundary tolerance in pixels;
   preserve holes; tune sampled-spline point spacing; and choose how adaptive spline import should fall back when the
   requested tolerance cannot be met.
3. **Edit** – double-click the ROI object to open the ROI editor tabs. Use spline/polygon/rectangle tools in the ROI toolbar.
4. **Convert to mask** – **File → To Mask Image...** exports the ROI back into a mask image after edits.
5. **Undo support** – ROI edits push onto a per-object undo stack, so Undo/Redo apply locally.
6. **Save** – Save writes to the original ROI file; Save As lets you export to a new destination.

### 4.4 Region Annotations

1. **Load** – **File → Load RegionAnnotation...** and select Atlas `.reganno` files.
2. **Import label images** – use **Import Label Image...** to convert a label volume into Atlas annotations.
3. **Edit** – open the annotation editor in the Edit and Output dock. Modify labels, merge/split as needed.
4. **Export** – **Export Label Image...** writes label data to disk.
5. **Alias** – create aliases to compare different styling or visibility combinations.

### 4.5 Puncta Sets

Atlas stores a puncta set as a collection of detected or annotated points with positions, radii, intensities, and other
measurements. Use **File → Load Puncta...** to open Atlas `.nimp`, Vaa3D `.apo`/`.marker`, or simple `.txt`/`.xyz`
point files. Atlas can save `.nimp`, `.apo`, and `.txt`; use `.nimp` when you need to preserve the complete Atlas
punctum data.

#### Detect puncta from a 3D image

1. Choose **Puncta → Detect Puncta...**. Detection accepts a 3D image with one time point; a time-sequence image is
   rejected.
2. Select **Input Image**. Atlas proposes result and log filenames beside the image; change them before starting if
   necessary.
3. Confirm **Voxel Size (um)**. Atlas fills these values when the image contains usable spacing metadata. If it does
   not, enter the X/Y/Z spacing in micrometers. **Detect From File** can read spacing from a selected LSM file.
4. Select the **Puncta Channel**. Leave **Puncta Threshold** at `-1` for automatic thresholding, or enter a value from
   `0` to `255` to override it.
5. Optional: select a **Tube Channel** containing the neuronal structure when you want soma-aware detection. The tube
   channel must differ from the puncta channel. This enables **Tube Threshold**, uses **Soma Puncta Threshold** for
   the soma region (`-1` means automatic), and requires valid voxel spacing.
6. Optional: add one or more **Input Swcs** to assign nearby detections to reconstructed neurons. Assignment runs only
   when both SWCs and a Tube Channel are supplied. Atlas then also writes per-SWC puncta files beside the SWCs; an
   additional ambiguous-puncta file is written when a detection cannot be assigned uniquely.
7. Check the output fields, then click **Detect**:
   - **Output All Puncta File** is the required main `.nimp` result.
   - **Output All Soma Puncta File** is used when a Tube Channel is selected.
   - **Output Log File** is required and records the detection run.
   - Atlas also writes companion `*_filtered_puncta.nimp` files (and a filtered soma file when applicable) beside the
     selected results.
8. Detection writes files; it does not automatically add the result to the current document. After it finishes, use
   **File → Load Puncta...** to load the main result, then open the 3D window if you want to inspect it with the source
   image.

#### Review and edit puncta

1. Double-click the puncta object in **Objects Manager** to open its table in the **Edit and Output** dock. The table
   shows score, XYZ position, radius, volume, mass, and intensity measurements and can be sorted by column.
2. In 3D, click a punctum to select it; `Ctrl`-click toggles additional puncta. The corresponding table rows are
   selected and scrolled into view. Selecting table rows updates the 3D selection in the same way.
3. Double-click a table row to recenter the 2D and 3D views on that punctum.
4. Right-click a selected punctum or selected table row to choose an edit:
   - **Delete Selected Puncta** removes one or more selected puncta. `Delete` and `Backspace` are shortcuts.
   - **Transfer Selected Puncta to Another File...** moves the selection to another loaded puncta object; this action
     is available only when a second puncta object is loaded.
   - **Merge Selected Puncta** combines two or more selected puncta.
   - **Split Punctum...** splits exactly one selected punctum into 2–10 parts using Gaussian-mixture fitting.
5. Edits use the puncta object's undo stack. Use **Undo/Redo**, then **Save** (`Ctrl/Cmd+S`) or **Save As...** to
   persist the result. Unlock the object in **Objects Manager** first if selection or edit actions are disabled.

![A selected punctum, its table row, and the puncta editing context menu](images/puncta-editing-context-menu.png)

*A selected punctum is highlighted in both the 3D view and its table row. Right-click either selection to open the
editing menu; actions are enabled according to the number of selected puncta and loaded puncta sets.*

**Puncta → Generate Analysis Text Files...** is a batch worklist tool, not an export of only the puncta object that is
currently selected. Open or create its CSV worklist, supply the image/SWC/puncta inputs and output folder for each
row, save the worklist, and click **Generate**.

### 4.6 SWC Trees

1. **Load** – **File → Load Swc...**. Atlas avoids loading the same SWC file twice when it resolves to the same source path.
2. **Edit** – open the SWC editor to adjust node positions, prune branches, annotate attributes.
3. **View settings** – adjust line thickness, color schemes in Object View Setting.
4. **Save** – Save writes to the source path if the format supports writing; otherwise Save As prompts for a new file.
5. **Trace (interactive)** – use the **Trace** tool to create or extend SWC trees from an image (section 5.7).

#### SWC node selection (2D + 3D)

Atlas uses neuTube-style SWC node selection semantics:

- **Click**: select one node.
- **Ctrl/Cmd + click**: append/toggle nodes in the selection.
- **Shift + click**: range-select nodes along the SWC tree between the selection anchor and the clicked node.

The SWC node **context menu** operates on the *current node selection*.

#### SWC node context menu (2D)

Right-click an SWC node in the 2D view to open the node context menu.

**Top-level interaction actions (2D)**

- **Extend** (`Space`): enters extend mode.
  - **Left-click** on the image/background to extend from the single selected node.
  - Hold **Ctrl** while clicking to disable path computation (plain extend).
  - **Right-click** to exit extend mode.
- **Connect to** (`C`): enters connect-to mode.
  - **Left-click** a target SWC node to connect; then the mode exits.
  - **Right-click** to exit connect-to mode without connecting.
- **Move to Current Plane** (`F`): sets the **Z** of all selected nodes to the current slice.
- **Move Selected (Shift+Mouse)** (`V`): enters move mode.
  - Hold **Shift** and drag with the mouse to move selected nodes in XY.
  - **Right-click** to exit move mode.
- **Estimate Radius**: refits radius (and may refine XY) for the selected nodes using the currently configured Trace Settings source image/channel.

**Editing / inspection submenus (shared with 3D)**

- **Delete** (`X`): deletes selected nodes (descendants become new roots).
- **Delete Unselected**: deletes all unselected nodes (descendants become new roots).
- **Break** (`B`): breaks parent-child links between selected nodes.
- **Connect** (`C`): connects selected nodes into one tree.
- **Merge**: merges selected nodes into one node.
- **Insert** (`I`): inserts nodes between adjacent selected nodes.
- **Interpolate**:
  - **Position and Radius**
  - **Z**
  - **Position**
  - **Radius**
- **Select**:
  - **Downstream**, **Upstream**, **Neighbors**, **Host branch**, **All connected nodes**, **All nodes** (`Ctrl/Cmd+A`)
- **Advanced Editing**:
  - **Remove turn**, **Resolve crossover**, **Join isolated branch**, **Join isolated brach (across trees)**, **Reset branch point**
- **Change Property**:
  - **Translate**, **Change size**, **Set as a root**
- **Information**:
  - **Summary**, **Path length**, **Scaled path length**

**Bottom actions (2D)**

- **Add Neuron Node** (`G`): enters add-node mode.
  - **Left-click** on the image/background to add an isolated SWC node at that location.
  - **Right-click** to exit add-node mode.
- **Locate node(s) in 3D**: opens/centers the 3D view around the selected node(s).

#### SWC node context menu (3D)

Right-click an SWC node in the 3D view to open the node context menu.

The 3D menu includes the same shared editing/inspection submenus as 2D, plus 3D-specific actions:

- **Extend** (`Space`, toggle): enables 3D extend mode (click in the volume to extend from the single selected node).
- **Connect to** (`C`): connects the single selected node to a clicked target node.
- **Move Selected (Shift+Mouse)** (`V`, toggle): enables 3D move mode (drag to move selected nodes).
- **Locate node(s) in 2D**: centers the 2D view on the selected node(s).
- **Change type**: changes SWC node type using neuTube-style type picking options.
- **Add neuron node** (toggle): adds a new SWC node at the clicked 3D position (depth is inferred from nearby nodes).

#### SWC document menu actions (file-based)

Atlas also exposes SWC-wide utilities in the menu bar:

- **Swc → Edit SWC...**: opens the SWC editor for a chosen SWC object.
- **Swc → Subtract SWCs...**: subtracts one or more SWCs from an input SWC and writes an output SWC file.
- **Swc → Rescale SWC...**: applies pre-scale translation, scaling, and post-scale translation to an input SWC and writes an output SWC file (resolution fields are in **μm/pixel**).

Related image → SWC utilities:

- **Image → Binary -> SWC...**: skeletonizes a binary mask image into an SWC file (neuTube-style binary-to-SWC).

### 4.7 Meshes

1. **Load** – **File → Load Mesh...**.
2. **Inspect** – Object Detailed Info shows metrics such as bounding box, surface area, volume, and curvature statistics.
3. **Aliases** – create multiple aliases to compare shading or transformations without duplicating geometry.
4. **Save** – Save As writes to canonical formats; Save uses the original format if writeable.

### 4.8 SVG Overlays

1. **Load** – **File → Load Svg...**.
2. **View** – overlays appear in both 2D and 3D (if applicable) for labeling or outlining features.
3. **Aliases** – maintain variants with different styling by making aliases.
4. **Save** – Save writes to the original SVG path.

### 4.9 2D Animations

1. **Create** – **Animation → Make 2D Animation**; name the animation.
2. **Edit** – open the animation tab in Edit and Output. Set keyframes, timing, interpolation.
3. **Bind view** – the animation references the current 2D view; ensure the animation is visible to preview.
4. **Save** – Save or Save As to store `.animation2d` files.
5. **Export** – when exporting image sequences/video, Atlas waits for any asynchronous rendering work (e.g. Neuroglancer tile refinement) to complete before capturing each frame; cancel to stop waiting.

### 4.10 3D Animations

1. **Load** – **File → Load 3D Animations...** (`*.animation3d`).
2. **Create** – in the 3D window use **Animation → Make 3D Animation**.
3. **Bind view** – the animation becomes active once the 3D window is ready.
4. **Edit** – double-click the animation object in **Objects Manager** to open the animation editor in the bottom **Edit and Output** dock.
5. **Export** – use the animation editor’s export panel (section 8.3) or headless export (section 8.4).

#### How 3D animations work (keyframes + interpolation)

Atlas 3D animations are **keyframe-based**:

- Each animatable “thing” (camera or a UI parameter like visibility, opacity, transform, clipping, etc.) has a **track**.
- A track contains **keys**: `(time, easing/type, value)`.
- During playback at time `t`, Atlas evaluates each track:
  - If a track has keys, Atlas interpolates between the surrounding keys and writes the result into the live scene parameter.
  - If a track has **no keys**, Atlas leaves the parameter at its current scene value (**scene fallback**). This is useful while authoring, but it also means an animation can become non-deterministic if you never keyframe a parameter.

**Key easing / interpolation**

- Each key has a **Type** (an easing curve) that controls how time is eased between the previous key and this key:
  - **Linear** – constant speed change.
  - **In/Out/InOut Quad/Cubic/...** – ease-in/ease-out curves.
  - **Switch** – step/hold (no interpolation; value jumps at the key time).
- Parameters that do not support interpolation automatically restrict to **Switch** keys.

**Camera track interpolation**

- Camera tracks also have an **Interpolation Method**:
  - **Center** – the default. Atlas interpolates the focal center, center distance, and orientation. This is the best fit for normal trackball/orbit animation because the camera keeps orbiting around the intended look-at point.
  - **Position Spline** – Atlas evaluates the camera eye position with a Kochanek-Bartels TCB spline, while orientation still follows the normal eased camera interpolation.
  - **Position Rotation Spline** – Atlas evaluates both camera eye position and camera rotation with TCB splines.
- To change the method in the UI, select the `.animation3d` object in **Objects Manager**, then use **Object View Setting → Animation3D → Camera Interpolation Method**.
- Use spline modes only for deliberate fly-through/free-camera paths where the eye position is the authored path. For object-centric orbit shots, **Center** is strongly advised and usually produces the intended result.
- Camera TCB controls are per key. **Tension**, **Continuity**, and **Bias** each accept values in `[-1, 1]`; `0` is the neutral/default shape.
- Key **Type** still controls timing/easing between keys. TCB controls the spatial shape of the camera path. A **Switch** key also creates a hard boundary between spline ranges.

#### The “Save Key Frame” button (full-scene snapshot)

The main workflow tool is **Save Key Frame**:

- **What it does:** At the current timeline time, Atlas snapshots the **entire current 3D scene state** into the animation by writing keys for:
  - the **Camera** (global track),
  - each object’s **3D view-setting parameters** (including visibility, transforms, appearance, and per-object cuts),
  - plus the 3D “pseudo-objects” that also have view settings: **Background**, **Axis**, and **Lighting**.
- **Why it matters:** This avoids accidental scene fallback and makes playback/export reproducible.
- **Best practice:** Always create a baseline keyframe at `t = 0.0` after you have loaded the objects you care about. If you load/add more objects later, re-run **Save Key Frame** at `t = 0.0` so the animation remains self-contained.

#### Editing UI: timeline, tracks, and keys

Open the editor by double-clicking the 3D animation item in **Objects Manager**.

<!-- > 📸 **Screenshot to add:** 3D animation editor inside the bottom “Edit and Output” dock.
  Suggested filename: docs/images/animation_editor.png

  Annotate:
  - Playback row: Speed, Go to Start/End, Reverse Play, Play, Repeat, Duration, Current Time, Save Key Frame.
  - Timeline toolbar icons: Export Animation (camcorder), Remove Redundant Keys (cleanup), Zoom In/Out, Fit Timeline.
  - Timeline view: object rows (Camera + objects), expanded parameter tracks, colored tracks, and example keys.
  - Export panel visible (after toggling Export Animation).
-->

The editor has three parts:

1. **Playback row (top)**
   - **Speed** (playback multiplier), **Go to Start**, **Reverse Play/Pause**, **Play/Pause**, **Go to End**, **Repeat**.
   - **Duration** (seconds) and **Current Time** (seconds).
   - **Save Key Frame**:
     - Button: **Save Key Frame**
     - Shortcut (when the editor has focus): `Ctrl+K`

2. **Timeline toolbar (left of the time axis)**
   - **Export Animation** (camcorder icon): toggles an export panel inside the editor.
     - Use it to render the current animation to a video file (`*.mp4` / `*.mov`).
     - Export options (3D):
       - **Stereo** + **Stereo Type** (Half/Full side-by-side).
       - **Use Window Size** or a **Custom Image Size**.
       - **Frames per Second**, **Start Frame**, **End Frame** (`-1` means “until the end”).
       - **Tile Size / Tile Border** for very large outputs.
       - **Output filename**, then click **Export**.
     - See section 8.3 for export details and troubleshooting.
   - **Remove Redundant Keys** (cleanup icon): removes keys that do not change the track’s value.
     - This is a cleanup step to reduce timeline clutter after you are happy with the motion.
     - Keys are considered redundant when their stored value matches neighboring keys (i.e., they do not affect interpolation).
     - Boundary keys are preserved so the track keeps explicit endpoints.
     - This operation is undoable (standard Undo/Redo) and **never** runs implicitly on save.
   - **Zoom In / Zoom Out**: changes timeline scale (seconds → pixels) without changing the animation timing.
   - **Fit Timeline to Window**: rescales so the full duration fits in the visible area.

3. **Timeline view (object list + key area)**
   - **Rows**:
     - Global rows: e.g., **Camera**.
     - Per-object rows: one row per object included in the animation.
   - **Expand/collapse an object**:
     - Double-click an object row (or click the arrow) to expand.
   - **Track filtering (“Show All ...”)**:
     - When expanded, Atlas shows a minimal set of tracks by default (always includes `Visible`, plus any tracks that already have more than one key).
     - Click **Show All ...** to reveal all available parameter tracks for that object; click again (now labeled **Hide ...**) to return to the minimal view.
   - **Track color**:
     - Each parameter track has a colored square; click it to change the track color (useful when many keys overlap visually).
   - **Missing objects**:
     - If an animation references an object that is not loaded in the current scene, its row appears as “`<Type> not loaded`”, and its tracks may not be editable until the object is loaded.

**Key operations**

- **Add a key at a specific time:** Right-click a parameter-track row and choose **Add Key Here**.
  - The key’s value is captured from the current bound parameter state.
- **Move a key in time:** Drag the key horizontally.
- **Edit a key:** Double-click a key to open the key editor dialog:
  - Edit **Time**, **Type (easing)**, and the **Value**.
  - Camera keys additionally expose position and rotation TCB spline controls (tension/continuity/bias) for spline camera paths.
- **Delete keys:** select one or more keys (rubber-band selection works), then press `Delete` or `Backspace`.

**Undo/redo**

- Animation edits are undoable using the standard **Edit → Undo / Redo** (or `Ctrl/Cmd+Z`, `Ctrl/Cmd+Shift+Z`).

### 4.11 Alias Objects

1. Select one or more objects in the Objects Manager.
2. Right-click and choose **Make Alias**. Atlas creates a new object ID referencing the same underlying data.
3. Configure separate view settings or animations for the alias.
4. Use Full Resolution rendering or unique color maps per alias to stage complex scenes.

Aliases remain separate selection targets in 3D even though they share the same underlying data.

---

## 5. 2D Workspace Skills

### 5.1 Navigation Fundamentals

Atlas is designed to stay responsive on **large-scale images**. The 2D view is viewport-driven: when you pan/zoom, Atlas updates the visible region and (for paged/progressive sources) may refine imagery as data becomes available.

1. **Zoom (keyboard / toolbar)**
   - Use **View → Zoom In / Zoom Out**, the toolbar zoom icons, or:
     - Zoom in: `Ctrl/Cmd` + `=` (or `+`); `=` / `+` also work when the 2D window has focus
     - Zoom out: `Ctrl/Cmd` + `-`; `-` also works when the 2D window has focus
   - **Zoom to the mouse cursor (highly useful on large images):**
     1. Move the mouse over the feature/area you care about.
     2. Press the zoom shortcut (or click the zoom toolbar buttons).
     3. Atlas zooms **around that point** (the view zoom anchor is “under mouse”).
     - If your cursor is not over the 2D view, zoom behaves like a normal centered zoom.
   - You can also type an exact zoom percentage in the **Zoom** widget (percent scale).
   - Trackpad/touch devices: pinch zoom is supported on compatible hardware.

2. **Pan / scroll**
   - Mouse wheel scroll pans the view (scrollbars) when the scene is larger than the viewport.
   - Switch to **Scroll Hand Drag** mode to pan by left-dragging.
   - Trackpad/touch devices: two-finger pan is supported on compatible hardware.

3. **Rubber band selection**
   - Switch to **Rubber Band Drag** mode, then left-drag to draw a selection rectangle.

4. **Fit into window**
   - Use **View → Fit Into Window** (or the toolbar button) to fit the full scene bounds into the current view.

### 5.2 View Styles and Slicing

1. **Normal View** – displays the current slice (controlled by the slice spin box below the view).
2. **Maximum Z Projection** – integrates all slices along Z. Atlas updates the displayed slice range to match the projected span.
3. **Montage View** – arranges slices into a grid; adjust columns via the “Montage Columns” parameter. Atlas computes rows based on dataset depth.
4. **Time navigation** – for time-series data, adjust the time spin box.
5. **Viewport readout** – use the current view controls when you need to inspect the exact area being displayed.

Shortcuts and tips:

- **Slice stepping (Normal View only):** `Left` / `Right` arrow keys move one slice backward/forward.
- **ROI across slices:** ROI tools operate over the “current slice range”:
  - Normal View: current slice only
  - Maximum Z Projection: the full Z range shown by the projection

### 5.3 ROI Authoring Tools

Atlas provides interactive ROI drawing tools that work in two closely related modes:

- **ROI mode**: creates and edits ROI objects.
- **RegionAnnotation mode**: creates region-annotation shapes associated with labeled regions.

#### Step 1: choose ROI mode

Use the **ROI Mode** drop-down in the toolbar:

- **ROI** – writes ROI shapes into the current ROI object.
- **RegionAnnotation** – writes shapes into the current Region Annotation object.

#### Step 2: choose a drawing tool

Select one of the ROI tools (toolbar icons):

- **Spline**
- **Polygon**
- **Rectangle**
- **Ellipse**
- **Cut** (polyline; primarily used for line-style annotations in RegionAnnotation mode)

#### Step 3: choose how your new shape combines with existing ROI

At the moment you start drawing (first click), the keyboard modifier determines the operation:

- **No modifier**: **New** (create a new shape operation).
- **`Ctrl` held**: **Add** (union / merge into existing ROI).
- **`Alt` held**: **Subtract** (carve out from existing ROI).

Keep the modifier consistent while placing points; the operation is chosen at the start of the gesture.

#### Step 4: draw the ROI (per tool)

All drawing happens directly in the 2D view.

**Spline tool (closed shape)**

- **Add points:** left-click to place control points; move the mouse to preview the next segment.
- **Freehand sketch:** you can left-drag to sketch; Atlas will sample points as you move.
- **Finish / close:** either:
  - **Double-click** to close the spline and commit it, or
  - Click the **starting marker** (the first white point) to close and commit.
- **Undo last point while drawing:** press `Esc`.
  - `Esc` removes the last placed point; pressing `Esc` repeatedly walks back.
  - If you have not placed any additional points, `Esc` cancels the in-progress shape.

**Polygon tool (closed shape)**

- **Add vertices:** left-click to add vertices; move the mouse to preview the next edge.
- **Freehand sketch:** you can left-drag to trace a polygonal outline (adds many vertices).
- **Finish / close:** either:
  - **Double-click** to close and commit, or
  - Click the **starting marker** to close and commit.
- **Undo last vertex while drawing:** press `Esc` (same behavior as spline).

**Rectangle tool**

- **Draw:** left-click and drag to define the rectangle.
- **Commit:** release the mouse button to create the rectangle ROI.
- The `Ctrl`/`Alt` modifier at the initial press selects Add/Subtract semantics.

**Ellipse tool**

- **Draw:** left-click and drag to define the ellipse bounds.
- **Commit:** release the mouse button to create the ellipse ROI.
- The `Ctrl`/`Alt` modifier at the initial press selects Add/Subtract semantics.

**Cut tool (polyline)**

- **Draw:** left-click to start; add points by clicking (or sketch by dragging).
- **Finish:** double-click to end the line.
- In **RegionAnnotation** mode this creates a line-style ROI/annotation; for “cutting away” from an ROI object, use `Alt` (Subtract) with Spline/Polygon/Rectangle/Ellipse tools.

#### Step 5: edit existing ROI geometry (after creation)

- **Control points:** ROI shapes expose editable control points (small markers). You can rubber-band select them and press `Delete`/`Backspace` to remove selected control points.
- **Rotate selected control points (ROI refinement):**
  - Clockwise: `Ctrl+R`
  - Counterclockwise: `Ctrl+Alt+R`
  - Each press rotates selected control points by **1°** around the **last point you clicked** in the 2D view (rotation pivot).
- **Context menu (right-click):**
  - On polygon/spline/line shapes you can use **Add Ctrl Point Here** to insert a new control point.
  - Some modes expose additional operations like “Subtract Next Selected Shape...” for boolean edits.

#### Step 6: undo/redo and conversion

- **Undo/redo:** `Ctrl/Cmd+Z` and `Ctrl/Cmd+Shift+Z` apply to ROI edits through the ROI document undo stack.
- **Convert to masks:** use the ROI document actions described in section 4.3.

### 5.4 Selection, Copy, and Paste

- `Ctrl/Cmd+C` copies the current ROI or selection.
- `Ctrl/Cmd+V` pastes into the current ROI or Region Annotation target at the **last left-clicked point** in the 2D view.
- Right-click in the 2D view for paste variants:
  - **Paste Here**
  - **Paste Horizontally Flipped**
  - **Paste Vertically Flipped**
- Use the context menu in Objects Manager to copy file paths or show items in the OS file browser.

### 5.5 The Edit and Output Dock

1. **Access** – double-click an object in Objects Manager or choose **Open Edit Widget** from context.
2. **Tabs** – each object with an editor gets its own tab labeled `Edit <Name [ID]>`. Titles update automatically when objects are renamed or modified.
3. **Log Output** – the first tab collects log lines for troubleshooting and progress tracking.
4. **Closing tabs** – click the close button. The log tab remains available at all times.

### 5.6 Logging View Changes

- Watch the status bar for quick updates.
- Open the log tab to see details (e.g., ROI operations, animation binding, 3D engine events). Each log entry helps correlate actions with underlying system behavior.

### 5.7 Interactive Tracing

Atlas includes an interactive neuron tracing workflow (ported from neuTube) that generates or extends SWC trees from 3D image data.

Before you trace, use **Trace Settings** to explicitly select:

- The **source Image + Channel** to trace from
- The **SWC Target** to trace into (create new or attach to an existing SWC)

Trace tool state and Trace Settings are shared between the 2D and 3D windows, so changes in one window apply to the other.

#### Step 1: enable the Trace tool

1. In the 2D or 3D window toolbar, toggle **Trace** (the trace icon).
2. Atlas enables “trace tool” mode and automatically shows the **Trace Settings** dock (right side, tabbed with other view settings).

Notes:

- Tracing is currently available only in **Normal View** (not Max Z Projection or Montage).
- While tracing is running, Atlas blocks starting a second trace until the first finishes.

#### Step 2: choose the source image and channel

In **Trace Settings → Source**:

1. **Image:** choose which image object you want to trace from.
2. **Channel:** choose which channel within that image to use.
   - Channel entries use the image’s display names (when available) and are colorized to match the channel color parameters.

If you have multiple images loaded:

- In the **2D view**, the trace seed must be placed **within the selected source image**. Clicking outside the selected image does nothing.
- In the **3D view**, the trace seed must be placed on the selected source image volume, and the selected **trace channel must be visible** in that 3D image’s view settings. If the channel is hidden, Atlas will not show the Trace menu (because the pick would not be meaningful for an invisible channel).

#### Step 3: choose the SWC target (create new vs attach)

In **Trace Settings → SWC Target**:

- **Create new SWC**: the first trace creates a new SWC object; after it is created, Atlas automatically reuses that SWC for subsequent traces for the same `(image, channel)` so repeated traces extend the same tree instead of creating a new file each time.
- **Attach to existing**: choose an existing SWC from the dropdown. New branches are appended to that SWC.

The mapping from `(image, channel)` to SWC target is stored **in memory for the current session** (it is not currently a durable scene setting).

Transform note:

- When tracing creates a **new** SWC, Atlas initializes that SWC’s view transform to match the source image so the SWC overlays the image in 2D/3D. This is a one-time initialization; if you later change the image transform, Atlas does not automatically keep the SWC transform in sync.

#### Step 4: trace from a seed point (left-click)

With the Trace tool enabled and Trace Settings configured:

1. Move the cursor to the desired seed point.
2. **Left-click** on the image/volume background to open a small **Trace** menu.
3. Click **Trace** to start tracing from that seed.

In the **3D view** specifically:

- The Trace menu is only shown if the configured trace channel is currently visible for that volume (for example, the channel’s “Show Channel N” toggle is enabled). If the channel is hidden, Atlas does nothing on click.
- Atlas chooses a seed location near your click using the configured channel’s signal along the view ray.

Selection behavior:

- Clicking on selectable objects (for example SWC nodes) prioritizes selection/editing. Tracing is intended for clicks on the image/background.

#### Step 5: adjust tracing parameters (optional)

In **Trace Settings → Tracing Config**, you can adjust key neuTube tracing parameters (score thresholds, fitting/refit options, crossover tests, etc.).

In **Trace Settings → Z-to-XY Ratio**, Atlas also shows the metadata-derived tracing anisotropy and a per-image/channel override:

- **Derived** shows the value Atlas computes from the image metadata.
- **Override** lets you force an explicit tracing value for the selected image/channel pair.
  - By default, Atlas enables the override and initializes it to `1.0` for a new image/channel selection.
  - Uncheck **Use override** to fall back to the metadata-derived value.
- **Effective** shows the exact value that the interactive tracer will use.
- `zToXYRatio` means `voxelSizeZ / voxelSizeXY`, where Atlas derives `voxelSizeXY` as `(voxelSizeX + voxelSizeY) / 2`.

These settings are applied to subsequent traces and are intended to match neuTube semantics.

---

### 5.8 Automatic Tracing and Background Tasks

Atlas also supports **automatic tracing** (ported from neuTube) which traces an entire neuron structure from an image channel without requiring an explicit seed click.

Automatic tracing runs as a **background task** so the UI stays responsive.

#### Step 1: open the Auto Trace dialog

1. Use either:
   - the **Auto Trace** toolbar button (in the View toolbar), or
   - **Image → Auto Trace...**
2. In the dialog, explicitly choose the source to trace from:
   - **Image**
   - **Channel**
   - **Time** (for time-series images)

#### Step 2: choose output files and Auto Trace options

In the Auto Trace dialog, choose where results should be written:

- **Output SWC**: the SWC file path to write (Atlas will write the file, then optionally load it back into the scene).
- **Output Log File**: a text log containing the full parameter set and major processing steps (useful for debugging and reproducibility).
- **Load result SWC into the scene when finished** (recommended): when enabled, Atlas loads the generated SWC as a new SWC object when the task finishes successfully.

Output paths are auto-suggested based on the selected image/channel/time, but you can override them.

In the Auto Trace dialog:

- **Z-to-XY Ratio**
  - **Derived** shows the tracing `zToXYRatio` computed from the selected image metadata and the current downsample ratio.
  - **Override** lets you replace that metadata-derived value with an explicit tracing `zToXYRatio` for the selected image/channel.
    - By default, Atlas enables the override and initializes it to `1.0` for a new image/channel selection.
    - Uncheck **Use override** to fall back to the metadata-derived value.
  - **Effective** shows the exact value that Auto Trace will launch with.
  - `zToXYRatio` means `voxelSizeZ / voxelSizeXY`, where Atlas derives `voxelSizeXY` as `(voxelSizeX + voxelSizeY) / 2`.
- **Computational budget**
  - **Default** (recommended): uses the default tracing configuration.
  - Or uncheck Default and pick a budget level (1–6). Higher levels can take longer and sometimes improve results.
- **Optimal Node Resampling** (recommended): produces a less redundant SWC by resampling after tracing.
- **Trace on downsampled image** (optional): traces on a downsampled copy of the selected channel/time.
  - Choose an **XY ratio** and a **Z ratio** (integer factors). Larger ratios mean a smaller image (faster/less memory, but can lose fine detail).
  - The generated SWC is automatically **rescaled back to the original image coordinates** (x/y/z and radii).
- **Blocked tracing (large image / resumable)**:
  - Use this for disk-cached or Neuroglancer datasets that are too large to trace as one in-memory volume.
  - Atlas writes a session folder containing `manifest.json`, immutable per-block checkpoints under `blocks/`, a rolling
    `result_tracing.swc`, the final `result.swc`, and `log.txt`.
  - Resume is allowed only for the exact same image source. Atlas binds the session folder to the selected source image,
    channel/time, downsample ratio, `zToXYRatio`, and block settings.
  - When resuming an existing blocked session, the dialog locks the effective `zToXYRatio` to the value stored in the
    session `manifest.json`.

#### Step 3: start and monitor the task

1. Click **Start**.
2. Atlas opens the **Tasks** dock (right side) and shows the running background task with:
   - A progress bar (estimated for tracing tasks)
   - A **Cancel** button (Auto Trace cancellation is supported; it stops at safe points in the algorithm)
3. If you try to quit Atlas while background tasks are still active, Atlas asks whether to
   **Cancel Tasks and Quit** or **Keep Atlas Open** so the tasks can continue running.

When the task finishes:

- If a trace result is produced, Atlas writes the **output SWC file** and (if enabled) loads it as a **new SWC object**.
- If no result is produced, the task completes with a “no trace result” message.

#### Step 4: run Auto Trace from the CLI

Atlas also exposes the migrated tracing runner through `--command`. This is useful for reproducible batch runs and for
running blocked tracing end to end outside the GUI.

Dense in-memory auto trace:

```bash
./Atlas --command \
  --trace path/to/input_image.tif \
  -o path/to/output.swc \
  --channel 1 \
  --time 0 \
  --z_to_xy_ratio 1.0 \
  --level 1
```

Blocked auto trace:

```bash
./Atlas --command \
  --trace path/to/input_image.nim \
  -o path/to/output_session_dir \
  --blocked \
  --downsample 2 2 1 \
  --channel 1 \
  --time 0 \
  --zscale 1.0 \
  --level 1
```

CLI tracing options:

- `--trace <input>`: run the tracing pipeline on the input image.
- `-o <output>`:
  - dense tracing writes a final SWC file at this path;
  - blocked tracing treats this path as the session directory and writes `manifest.json`, `blocks/`, `result_tracing.swc`,
    `result.swc`, and `log.txt` inside it.
- `--blocked`: use the blocked large-image/resumable tracing pipeline.
- `--channel <0-based>`: select the input channel to trace.
- `--time <0-based>`: select the input time point to trace.
- `--downsample <x> <y> <z>` or `--intv <x> <y> <z>`: trace on a downsampled signal volume. Dense tracing rescales the
  output SWC back to the original image coordinates. Blocked tracing uses the same tracing voxel space/session behavior
  as the GUI blocked worker.
- `--z_to_xy_ratio <v>` or `--zscale <v>`: override the tracing `zToXYRatio` used by the migrated tracing stack.
- `--level <n>`: choose the tracing level / computational budget.
- `--config <command_config.json>`: override the default command configuration file used to locate trace configs.
- `--verbose`: enable additional CLI logging.

Notes:

- CLI dense auto trace now uses the same `ZNeutubeAutoTraceProcess` wrapper as the GUI, including downsampled tracing and
  output rescaling.
- CLI blocked tracing now uses the same downsample-aware blocked worker contract as the GUI. The output session
  directory is resumable only for the same input source and the same effective tracing settings.
- `zToXYRatio` means `voxelSizeZ / voxelSizeXY`, matching the UI. `--zscale` is accepted as a CLI alias for
  compatibility with existing tracing terminology.

## 6. 3D Workspace Skills

### 6.1 Opening and Reusing the 3D Window

1. In the 2D window, choose **View → Open 3D Window** or press the toolbar button.
2. Atlas opens a synchronized 3D window that works with the same loaded data and selections as the 2D workspace.
3. Closing the 3D window releases GPU resources but keeps objects intact. Reopen at any time.
4. If a scene file contains 3D state, Atlas automatically opens the 3D window during load (see section 7.2).

### 6.2 Camera Navigation

**Smooth 3D navigation** is on by default for single-device views. Atlas keeps previews updating as you
move or resize the view and refines the image when you release the mouse or pause. If you prefer full
detail sooner, turn it off in **Settings → Rendering** and restart Atlas, or launch with
`--atlas_3d_smooth_navigation=false`. Movement may feel less smooth. Export quality is unchanged.

Atlas uses a classical **trackball/orbit** camera controller centered on the camera’s focal point (“Center”).

**Mouse (trackball)**

- **Rotate / orbit**: left-drag (also works with `Ctrl` + left-drag).
- **Pan / shift**: `Shift` + left-drag (moves both Eye and Center together, keeping the view direction).
- **Dolly / zoom**: mouse wheel scroll.
- **Roll**: `Alt` + left-drag (spins around the view axis).

**Keyboard nudges (discrete steps)**

- **Rotate**: `Ctrl` + arrow keys *(may require a numeric keypad on some keyboards/layouts)*.
- **Pan**: `Shift` + arrow keys *(same note as above)*.
- **Roll**: `Alt` + Left/Right *(same note as above)*.
- **Zoom in/out**: `Ctrl/Cmd` + `=`/`-`; `=` / `+` / `-` also trigger the 3D window zoom actions.

**Reset / framing**

- **Reset Camera**: toolbar button or **View → Reset Camera** fits all visible objects.
- **Frame specific objects**: use **Global View Setting → Camera Control → Focuses on Objects...** (section 6.4).

**Notes**

- Modifier keys are matched exactly. If you hold a different modifier (for example `Cmd`/Meta on macOS) while dragging, that gesture may stop matching the trackball controls.
- Right-click opens a context menu whose contents depend on what is under the cursor (some object types provide object-specific actions).
- For animation, the camera track's **Center** interpolation method matches this trackball/orbit model and is strongly advised for ordinary orbit/navigation shots. TCB spline modes are available for authored free-camera paths, but they are not a general smoothing default.

### 6.3 Object View Settings in 3D

1. Select an object in Objects Manager.
2. In the Object View Setting dock at right, adjust parameters such as visibility, transform (translation, rotation, scale), bounding box style, transfer functions, slice toggles, and per-object clipping.
3. For EM-style grayscale volumes, use **Apply EM Preset** to rewrite the current transfer functions and slice colormaps so intensity `0` is transparent while non-zero values remain opaque, and switch volume rendering to **Direct Volume Rendering**.
4. For `.animation3d` objects, the **Animation3D** view-setting group contains animation-path display options and **Camera Interpolation Method**.
5. Use the Global/Per-object tabs to manage render passes.
6. Changes immediately affect the 3D canvas; for heavy operations (full-resolution volume streaming) watch the progress toolbar.

#### Image channels and transfer functions

For an image object, **Show Channel N** toggles a channel. **Channel N Display Range** sets the intensity
interval for both the preview and the full-resolution view. Narrow the interval to see more contrast in dim
structures. If the two bounds meet, Atlas keeps the previous range. The source data stays unchanged.

Click the preview beside **Transfer Function N** to open the transfer function editor.

A transfer function is a piecewise-linear mapping from image intensity (horizontal axis) to color and opacity
(vertical axis). Its keys are the circular handles on the plot; the histogram behind them shows where the image
intensities are concentrated.

- Choose **Fit to Data** to set **TF Start** and **TF End** to the intensity range in the current channel
  preview. The button is unavailable while the histogram updates or when the preview has only one intensity.
- Click an empty part of the plot to add a key at that intensity and opacity.
- Drag a key horizontally to change its intensity and vertically to change its opacity. The two endpoint keys keep
  their endpoint intensities but can still move vertically.
- Double-click a key to change its color.
- Right-click a key for exact **Change Color**, **Change Opacity**, and **Change Intensity** controls, or to
  **Delete Key**. You can also select an interior key and press `Delete` or `Backspace`.
- To suppress background, place a low-intensity key at opacity `0`, then place another key near the weakest signal you
  want to retain and raise its opacity. Add more keys when different intensity bands need different colors or
  visibility.

Under **Compositing**, **Direct Volume Rendering** accumulates color and opacity separately for each channel,
then combines the channels using the depth of each channel's first visible sample. A faint foreground signal
can therefore bring deeper features in the same channel in front of another channel. MIP modes emphasize
high intensities. **Apply EM Preset** selects the dark-background EM mapping described above.

**Direct Volume Rendering** uses exponential opacity correction to keep uniform regions looking
consistent when you change **Sampling Rate**. Older scenes and animations may look more opaque.
To use the earlier linear scaling, enable **Settings → Rendering → Use linear opacity for Direct Volume Rendering**
and restart Atlas, or launch with `--atlas_volume_rendering_linear_dvr_opacity=true`.
This preference applies to all views and exports. Both modes limit each sample to full opacity.

#### Slices, cuts, and bounding boxes

- Enable **Show X Slice**, **Show Y Slice**, or **Show Z Slice**, then change the matching **Slice Position** to inspect
  an orthogonal plane at a specific voxel index. At native resolution, the plane passes through the centers of
  the selected layer's voxels. Atlas blends neighboring intensities within the plane for a smooth view when you zoom in.
  Advanced settings also provide second and oblique slice planes.
- **Slice Channel N Colormap** controls the color mapping used by explicit slice planes independently of the volume
  transfer function. Click its preview to open an editor where you can add, move, recolor, or delete mapping keys.
- **X Cut**, **Y Cut**, and **Z Cut** restrict the displayed subvolume along each axis. These are per-object cuts;
  section 6.4 describes scene-wide global cuts.
- **Bound Box** can show the transformed object bounds. Choose the bound-box mode, then adjust its line width and
  color when you need a spatial reference or want to verify cuts and transforms.

![A multimodal 3D scene combining an image volume and several surface meshes](images/multimodal-3d-scene.png)

*An image volume, colored surface meshes, and a wireframe reference mesh can share one scene while retaining
independent view settings. Slice planes, object bounds, axes, and the transform manipulator provide spatial context.*

#### Transform scale and voxel aspect

The per-object transform changes how an object is displayed without rewriting its source data. Edit translation,
rotation, and scale numerically, or use the on-canvas manipulator when it is available for the selected object. After
a large transform, use **View → Reset Camera** (or the toolbar button) to fit all visible objects again.

For images with valid voxel-spacing metadata, Atlas initializes the display scale automatically. In particular, its
Z scale is `voxelSizeZ / max(voxelSizeX, voxelSizeY)`: an image with `0.2 µm` XY spacing and `1.0 µm` Z spacing starts
with a Z scale of `5`. Do not apply that factor a second time. If the source has missing or incorrect spacing, adjust
the transform scale deliberately and verify the result against a known physical dimension.

**Quick transform shortcut (selected objects)**

- When a transform-enabled object is selected in 3D, you can rotate it in small increments:
  - `Alt+X`, `Alt+Y`, `Alt+Z`: rotate +1° around X/Y/Z.
  - `Alt+Shift+X`, `Alt+Shift+Y`, `Alt+Shift+Z`: rotate −1° around X/Y/Z.

### 6.4 Global View Settings in 3D

Global View Setting contains 3D parameters that apply to the **entire** 3D scene (camera, lighting, transparency, and global clipping/cuts). These settings are particularly useful while authoring 3D animations because they can be adjusted at a given time and captured with **Save Key Frame**.

#### Camera Control (buttons)

At the top of the global settings you will see a **Camera Control** widget with action buttons. These are higher-level camera operations than editing `Eye/Center/Up` numerically:

<!-- > 📸 **Screenshot to add:** Global View Setting dock focused on the “Camera Control” widget.
  Suggested filename: docs/images/global_view_setting_camera_control.png

  Annotate:
  - Azimuth/Elevation/Roll/Yaw/Pitch buttons + degree spin boxes.
  - Focuses on Objects... / Focuses on Objects (ignore clipping)...
  - Camera Points to Objects... / Camera Points to Objects (ignore clipping)...
  - Flip + XY/XZ/YZ preset buttons.
-->

- **Azimuth Camera**: orbit horizontally around the focal point (rotate the camera about the view-up vector).
- **Elevation Camera**: orbit vertically around the focal point.
- **Roll Camera**: rotate around the view axis (spin the camera).
- **Yaw Camera**: rotate the focal point around the camera position (turn the scene left/right from a fixed eye point).
- **Pitch Camera**: rotate the focal point around the camera position (turn up/down from a fixed eye point).

Framing helpers (opens an object chooser dialog):

- **Focuses on Objects...**: fits the camera to the selected objects **after clipping** (respects current cuts); preserves your current view direction.
- **Focuses on Objects (ignore clipping)...**: fits to the full object bounds, even if the objects are clipped.
- **Camera Points to Objects...**: moves the camera **Center** to the selected objects (after clipping) without moving the camera eye position.
- **Camera Points to Objects (ignore clipping)...**: same, but uses unclipped bounds.

View presets:

- **Flip**: look from the opposite side (flip view direction).
- **XY / XZ / YZ**: reset to an orthogonal view preset (fits the scene first, then rotates to the requested plane).

Animation tip: at a key moment, use these buttons to get the framing you want, then press **Save Key Frame** to capture the camera and global settings at that time.

#### Camera (parameters)

The **Camera** parameter group exposes the underlying camera state (for example `Eye Position`, `Center Position`, `Up Vector`, `Field of View`, and `Projection Type`). These values are animatable and are captured by **Save Key Frame**.

In general:

- Use **Camera Control** for framing/orbit-style moves.
- Use **Camera** parameters when you need exact numeric values (for reproducible views or fine adjustment).

#### Transparency, lighting, and fog

- **Transparency** controls how overlapping translucent objects combine.
  - On Vulkan, try **Per-Pixel Fragment List (PPLL Exact)** for complex translucent geometry.
    It can be faster than repeated peeling, but its GPU memory use grows with resolution and the number of overlapping fragments.
    OpenGL uses **Dual Depth Peeling** when you open a scene or play an animation saved with PPLL.
  - **Dual Depth Peeling** works on both backends. Try it for a few translucent layers or when fragment storage strains GPU memory.
  - **Weighted Average** and **Weighted Blended** approximate transparency for fast previews.
    **Blend No Depth Mask** and **Blend Delayed** are also available.
- **Lighting**: adjust scene ambient and per-light parameters (positions/colors/attenuation).
- **Fog** fades distant lit objects toward the fog colors. Adjust the range for linear fog or the density
  for exponential fog. The orientation axis stays clear.

#### Global cuts (scene-wide clipping)

X/Y/Z cut spans clip data globally; they affect all objects in the 3D scene.

- Global Cut Mode (per axis) determines how the two endpoints are recalculated when dataset bounds change:
  - Absolute: hold values in world units; clamp to the new range.
    - newLower = clamp(oldLower, min, max); newUpper = clamp(oldUpper, min, max)
  - Track Edges: pin each endpoint independently to the moving min/max using “Pin Lower/Pin Upper”. If a toggle is OFF, that endpoint holds its absolute value (clamped).
    - newLower = (PinLower ? min : clamp(oldLower, min, max))
    - newUpper = (PinUpper ? max : clamp(oldUpper, min, max))
  - Normalized [0..1]: store fractional endpoints f0,f1; recompute by linear interpolation on each bounds change.
    - newLower = min + (max−min)·f0; newUpper = min + (max−min)·f1
- Defaults: Track Edges with both toggles ON (shows full range and follows edges).
- Tips: Track Edges to keep “show all” or pin sides while the other stays fixed; Absolute to lock a fixed window; Normalized to keep a proportional window (e.g., 0.1→0.9).

### 6.5 Background, Axis, and Shortcuts Reference

- **Background dock** – select gradient colors, environment maps, or background images.
- **Axis dock** – expose axis gizmo parameters.
- **Shortcuts** – opens this guide directly to Section 12.1 for a quick keyboard-and-mouse reference.

### 6.6 The Progress Toolbar and Rendering Queue

1. Long-running processes (full-res rendering, screenshots, animation export) update the progress bar.
2. **Cancel Rendering** – stop the current render or capture job without exiting the application.

<!-- > 📸 **Screenshot to add:** 3D window with Progress toolbar visible during a render.-->
![3D rendering progress toolbar](images/Progress_toolbar.png)

### 6.7 Optional Vulkan Multi-Device Rendering

Vulkan multi-device rendering is disabled by default. To enable it for a 3D window, select Vulkan and provide a nonempty
device list before opening the window:

```text
--atlas_default_render_backend=vulkan
--atlas_vk_device_index=0
--atlas_vk_multi_device_tile_worker_indices=1
```

The values are preference-sorted Vulkan device indices. `--atlas_vk_device_index` independently selects the canonical
rendering and interaction engine. For a Vulkan 3D canvas, Atlas prepends that canonical device when a nonempty multi-device
list omits it; when the list already contains the canonical device, Atlas preserves the listed order. The resulting set must
contain at least two distinct compatible physical devices. An empty list keeps direct rendering. Atlas reads and normalizes
this set when a Vulkan 3D window is created. Switching away from Vulkan releases the pool, and switching back in the same
open window stays on direct rendering. Close and reopen the 3D window to apply the current interactive device configuration.

Atlas assigns one stable, full-height region to each device in the effective set, in left-to-right order. If Atlas prepends
an omitted canonical device, it owns the leftmost region; otherwise the user's order is unchanged. A device keeps that
position while regional presentation is enabled. The canonical engine handles all camera navigation, mouse and keyboard
gestures, picking, and object editing for the complete view. To answer a positional query, Atlas issues a synchronous,
read-only hit or depth query against the last completed attachments of the rendering engine that owns the clicked region.
Atlas maps any device-local handle back to the corresponding canonical handle. A worker-local runtime-mesh hit maps to
object-level selection on the canonical mesh filter; exact per-mesh selection remains available for document-owned meshes.
Alias object IDs remain distinct when their rendering payload is shared. Volume interaction uses the rendered volume depth
from the region under the pointer. While regional results
are invalidated or no regional frame has completed, picking queries behave as a miss until a fresh result is ready; camera
navigation remains canonical. Atlas does not perform a separate hidden full-canvas picking render. Regional rendering is
mono. Stereo rendering uses the canonical direct path instead of splitting eyes between devices. Each region is displayed
when its device finishes it, so one region may temporarily show a newer progressive result than another. Until a regional
result arrives, the latest direct full-frame image remains visible underneath it. Atlas schedules another regional update
when worker-local paging or LOD data becomes ready, and worker diagnostics use the normal 3D rendering error reporting path.

If interactive setup or a worker render fails, Atlas reports the error and resumes canonical direct rendering. That 3D
window stays on the direct path; close and reopen it to retry after correcting the configuration. Omitting the multi-device
list preserves ordinary direct rendering, as does OpenGL. Additional devices do not guarantee a speedup: aggregate progress
and final completion still wait for every region, and heterogeneous devices may also contend for CPU, driver, or
shared-memory resources. Validate image quality and measure the complete device set on representative scenes.

---

## 7. Scene Management

### 7.1 Saving Your Workspace

1. Ensure all objects are saved (use **File → Save** first; unsaved objects trigger prompts).
2. Choose **File → Save Scene...**.
3. Select a destination `.scene` file. Atlas records the directory to seed next time.
4. Atlas serializes:
   - loaded objects and their saved references,
   - per-object 2D view settings,
   - per-object 3D view settings,
   - global view settings for both the 2D and 3D workspaces.
5. Confirmation appears in the status bar (“scene saved as ...”).

### 7.2 Loading Scenes Step by Step

1. Load a `.scene` file using one of:
   - **Drag and drop** into the 2D window.
   - **File → Load Scene...**
   - **Command line**: pass the scene as a positional argument (e.g. `Atlas /path/to/example.scene`). This can be combined with flags such as `--atlas_default_render_backend=vulkan`.
2. Atlas parses the JSON, restores documents, and updates the Objects Manager.
3. Atlas restores the saved views. A scene saved with the 3D window open can reopen it even if all objects are 2D.

### 7.3 Troubleshooting Scene Loads

- **Missing files** – Atlas reports missing resources in a message box and continues loading remaining data. Use the Object Detailed Info dock to inspect paths.
- **Errors** – messages such as `Can not load scene <file>: <error>` appear when JSON parsing or object restoration fails. Check logs for stack traces.

---

## 8. Capture and Export

### 8.1 2D Screenshots

1. Open the Capture dock (View toolbar → Screenshot).
2. Choose **Capture Single Image** or **Capture Rotating Image sequence**.
3. Set filename handling:
   - Automatic numbering: choose folder and prefix.
   - Manual naming: enable “Use Manual Name” to invoke file dialog each time.
4. Decide on resolution:
   - Use window size or specify custom width/height.
5. Click **Capture**.
6. Atlas writes the captured 2D output as image files, typically PNG.
7. If the view contains async-rendered content (e.g. Neuroglancer), Atlas waits for refinement to complete before saving; cancel to stop waiting.

<!-- > 📸 **Screenshot to add:** 2D Capture dock with annotations of important controls.-->
![2D capture dock](images/2DCapture.png)

### 8.2 3D Screenshots

1. In the 3D window, open the Capture dock.
2. Choose mono or stereo (Half / Full side-by-side) output.
3. Set window or custom size. For large outputs enable tiling (tile size and border).
4. Optionally configure rotation sequences (axis, direction, duration, frame rate) for dynamic captures.
5. Click **Capture**. The engine renders the frame(s) and stores them in the target folder. For runtime Neuroglancer multiscale meshes, Atlas first freezes the fine visible mesh working set for the full capture view so tiled screenshots keep mesh detail consistent across tiles.
6. Monitor the Progress toolbar while Atlas preloads export mesh detail, renders, and writes the image. Use **Cancel Rendering** on that toolbar to stop an in-progress screenshot capture.
![3D capture dock](images/3DCapture.png)

### 8.3 3D Animation Export in the GUI

1. Prepare a 3D animation (section 4.10) and open its editor (double-click the animation in **Objects Manager**).
2. In the timeline toolbar, click the **camcorder icon** (**Export Animation**) to show the export panel.
3. Configure export options:
   - **Stereo** (optional) and **Stereo Type**:
     - Half side-by-side (default)
     - Full side-by-side
   - Choose **Use Window Size** to match the full 3D view in physical pixels when export starts, or set a
     **Custom Image Size**. Atlas rounds each odd dimension up by one pixel for video.
   - **Frames per Second**, **Start Frame**, **End Frame** (set `-1` to export until the end).
   - Optional: **Tile Size** and **Tile Border** for very large outputs (reduces GPU texture pressure).
   - **Output filename** (`*.mp4` / `*.mov`).
4. Click **Export**. Atlas renders frames and encodes the video, showing progress in the 3D window’s progress UI.
5. To stop an export, use **Cancel Rendering** in the 3D window progress toolbar. Check logs if an export fails mid-way (GPU memory pressure, missing files, or encoder errors).
![3D animation export panel](images/animationexport.png)

### 8.4 Headless 3D Animation Export

For automation or cluster rendering:

1. Prepare a `.animation3d` file and ensure referenced data is accessible.
2. Run Atlas with CLI flags:
   ```bash
   ./atlas \
     --run_export_3d_animation \
     --filename path/to/animation.animation3d \
     --output_filename path/to/output.mp4 \
     --output_fps 30 \
     --output_start_frame 0 \
     --output_end_frame 450 \
     --output_width 1920 \
     --output_height 1080
   ```
3. Optional flags:
   - `--overwrite`
   - `--output_image_folder_name frames`
   - `--skip_video_compression` (requires an explicit `--output_image_folder_name`; Atlas keeps the rendered frames and
     does not create or replace the video)
   - `--output_image_name_prefix frame_`
   - `--output_image_name_field_width 5`
   - `--output_tile_size 1080 --output_tile_border 64` (default for 3D animation export)
   - `--output_tile_size 512 --output_tile_border 64` for huge out-of-core or low-VRAM exports where smaller tiles improve page-cache reuse
   - `--limit_memory_usage_in_gb_to=<gib>` sets an explicit total host-memory sizing budget. A multi-process
     animation export divides the value among its active render workers. The default value of zero uses detected-memory
     sizing in each process.
   - `--use_gpu_devices=0,1`. With Vulkan, this is available on macOS, Windows, and Linux: Atlas divides the requested
     half-open frame range into adjacent, nonempty ranges and uses one single-device Atlas process per range; each frame is
     rendered by exactly one process, and multi-range exports launch child processes. The values are preference-sorted
     Vulkan device indices, and each process receives the matching `--atlas_vk_device_index` preference. With OpenGL,
     explicit animation devices remain Linux/EGL-only and the values are EGL device IDs. Invalid or incompatible Vulkan
     preferences warn and use automatic selection, which can place multiple workers on the same adapter. An empty list
     retains the ordinary one-process, one-device export path.
   - `--animation_gpu_device_frame_weights=2,1` optionally gives the listed animation devices positive integer frame
     shares. The values correspond one-to-one with `--use_gpu_devices`; an empty list keeps balanced ranges. Weighting
     changes only the size of each adjacent range: every frame still belongs to one process, and that process keeps the
     same document, renderer, and caches for the range's lifetime.
   - `--animation_worker_report_directory=<directory>` enables Vulkan-only diagnostic reports. Each successful rendering
     process atomically writes one JSON file containing its requested and actual adapter identity, frame range, and phase
     timings. Use a separate directory for each export; rerendering the same range on the same requested device in one
     directory replaces that report. An empty value disables the reports.
   - An explicit Qt `-platform <plugin>` option is passed unchanged to rendering and compression child processes.
     Child processes normally load the standard Atlas user settings flagfile. On a displayless Linux host, launch Atlas with
     `-platform offscreen` or `QT_QPA_PLATFORM=offscreen`. Linux OpenGL device selection uses a separate surfaceless EGL
     context and does not otherwise require Qt's `offscreen` plugin.
4. Monitor CLI logs for progress updates and errors while the export is running.
   On Windows, Atlas preserves redirection of standard output and standard error to files or pipes.
5. Atlas exits non-zero if the export reports an error. For a multi-process animation export, any worker error fails the
   export after every launched rendering worker has stopped; video compression does not start after a worker failure.

With **Full Resolution Rendering** enabled, Atlas refines each visible volume channel for up to
`--atlas_volume_rendering_maximum_round` rounds (default 100). At the limit Atlas displays or saves the
samples collected so far. Lower the limit for a quicker result or raise it if you need more detail.
The time per round depends on the data and the connection.

When a slice exceeds the available image cache, Atlas can display a preview while you work.
With **Full Resolution Rendering** enabled, exporting the slice may take longer. If Atlas cannot
load the required detail, it reports an error and leaves the affected frame unsaved.

For a paged 3D image, open **Object View Setting**, enable **Full Resolution Rendering** and turn on
**High-precision paged interpolation** when the depth of a maximum intensity projection matters.
For example, two nearly equal peaks can lie on opposite sides of a slice. Hardware filtering can
round them to a tie, in which case Atlas shows the nearer peak. The high-precision option blends
eight neighboring voxels in the shader and can distinguish closer peaks. It can slow rendering.

This option defaults to **off**. Atlas saves the choice with each image's view settings and uses it
for full-resolution volumes and slices, including exports. Changing it restarts refinement. Preview
images and images that fit without paging are unaffected.

In normal mode, Atlas rounds sample positions to a grid within each voxel before the GPU blends
neighboring values. For caches up to 2,048 texels along each axis, the grid has 8,192 steps per
axis when all three cache dimensions are powers of two and 256 steps per axis otherwise. The same
rule applies on every GPU. If any cache dimension exceeds 2,048 texels, Atlas already blends the
eight neighbors directly, so turning on high precision has no additional effect. Neither setting
changes the source data, memory budget or number of samples along the ray.

If a paged image changes when you return to the same view, run the optional
[GPU driver check](PAGED_SAMPLING_TEST.md). It creates its own image, checks OpenGL and Vulkan
and saves a local report. It leaves your settings unchanged.

If the limit stops refinement before Atlas can confirm completion, a command-line export logs a warning
and still succeeds. Finishing naturally on the last round produces no warning. Each export process logs
this warning at most once, so a multi-process animation can report it once per worker.

If image data remains unreadable after retries, the interactive view shows the available data and a
brief warning. A capture or export stops before saving the affected frame.

If rendering fails or you cancel, Atlas leaves the previous screenshot or video in place. Completed frames
in an explicitly selected image folder remain available. Once video encoding starts, the usual overwrite
setting applies.

### 8.5 Headless 3D Scene Export

For reproducible still-image capture from saved workspaces:

1. Prepare a `.scene` file and ensure all referenced data paths are accessible.
2. Run Atlas with the scene-export mode. The export uses the same headless width/height and overwrite flags as the
   animation exporter, and honors `--output_tile_size` / `--output_tile_border` when they are provided explicitly,
   but captures exactly one frame after loading the scene and applying its saved 3D state.
   ```bash
   ./atlas \
     --run_export_3d_scene \
     --filename path/to/workspace.scene \
     --output_filename path/to/output.png \
     --output_width 8000 \
     --output_height 8000 \
     --overwrite
   ```
3. Optional flags:
   - `--output_tile_size 1024 --output_tile_border 64`
   - `--limit_memory_usage_in_gb_to=<gib>` to set an explicit host-memory sizing budget
   - On Linux: `--use_gpu_devices=0`. The value selects an EGL device under OpenGL or the preference-sorted Vulkan
     device under Vulkan; Atlas configures the corresponding backend-specific device flag automatically.
   - For in-process Vulkan multi-device rendering of a fixed-size tiled capture, specify the complete device set with
     `--atlas_vk_multi_device_tile_worker_indices=0,1,...`.
4. An opt-in multi-device Vulkan still export can be run as follows:
   ```bash
   ./atlas \
     --run_export_3d_scene \
     --atlas_default_render_backend=vulkan \
     --atlas_vk_device_index=0 \
     --atlas_vk_multi_device_tile_worker_indices=0,1 \
     --filename path/to/workspace.scene \
     --output_filename path/to/output.png \
     --output_width 8000 \
     --output_height 8000 \
     --output_tile_size 1024 \
     --output_tile_border 64 \
     --overwrite
   ```
   The values are preference-sorted Vulkan device indices and form the complete selected device set for this headless
   fixed-capture command. At least two distinct compatible physical devices are required. Invalid, unavailable,
   incompatible, duplicate-index, or duplicate-device selections fail export without fallback.
   `--atlas_vk_device_index` selects the canonical engine independently, and the canonical adapter renders tiles only when
   its index is explicitly in this headless selected set. The canonical engine owns a private tile-worker pool; each
   selected noncanonical adapter runs a private render engine on its own rendering thread.

   Fixed-size scene capture uses the private pool only when the output is split into more than one tile. An untiled image is
   captured by the canonical engine and device even when the device-set flag is present, although Atlas still validates and
   initializes the requested pool before choosing that direct size branch. In a Vulkan 3D window, Atlas applies the
   canvas-specific canonical-device normalization described in Section 6.7 before enabling stable fixed-region
   presentation. Headless animation export does not use this pool; it assigns adjacent frame ranges to separate Atlas
   processes. On Linux, the one value accepted by
   `--use_gpu_devices` for scene export selects the canonical engine and is independent of the in-process device set.

   Different adapters or drivers can produce different pixel values, especially with depth- or fragment-order-sensitive
   transparency. Atlas assembles each adapter's tile without cross-device color or transparency reconciliation. Volume
   resource planning uses the canonical adapter's capability record across the selected set, so every selected adapter must
   support that plan as well as render the scene correctly. Atlas rejects devices whose advertised planning limits are lower
   than the canonical record. For heterogeneous devices, selecting the least-capable adapter with
   `--atlas_vk_device_index` is the conservative configuration. Validate the complete device set on the target scene, and
   use direct rendering or equivalent adapters when uniform output across tile boundaries is required.

   Compatible devices are not automatically selected by speed. Each participating engine claims one tile at a time from
   the shared queue while work remains, so engines that finish sooner naturally receive more tiles. Atlas cannot retract a
   tile already assigned to a much slower adapter. Private-engine setup and state synchronization also add fixed cost, and
   devices can contend for host CPU, driver, and shared-memory bandwidth while rendering concurrently. The multi-device
   option can therefore be slower than the fastest adapter alone; benchmark the exact device set, scene types, output size,
   tile size, and guard width before using it for performance-sensitive exports.

   Dynamic refill assigns later tiles according to observed completion. If heterogeneous adapters produce different
   pixels, a later tile can be assigned to a different adapter on another run. Exact assembled pixels and image hashes are
   therefore not guaranteed to repeat across runs even when the scene and command line are unchanged.
5. Atlas blocks until deferred `View3DGeneral` and per-object `View3D` scene settings finish applying, then captures
   the image file. There is no scene-apply timeout in this mode; the export does not proceed until the saved scene
   state is fully ready.
6. Atlas exits non-zero if scene loading, device selection, or image capture reports an error.

---

## 9. Workflow Recipes

### 9.1 Explore a New Dataset

1. **Create a new scene**: launch Atlas (main window empty).
2. **Load images**: drag a folder of `.tif` files onto the window. Atlas loads recognized formats, warns about unsupported ones.
3. **Inspect slices**: set view mode to Maximum Z Projection, then back to Normal to inspect key slices.
4. **Adjust channels**: in Object View Setting, hide channels to isolate structures.
5. **Open 3D view**: **View → Open 3D Window**.
6. **Enable full resolution** for the key object and note GPU memory in logs.
7. **Save scene**: **File → Save Scene...** (`dataset_exploration.scene`).
8. **Capture overview**: take a 3D screenshot for documentation.

### 9.2 Create and Refine ROIs with a Mask Image

1. **Load volume**: follow steps in section 9.1.
2. **Import mask**: **File → Import Mask Image...**, select a binary mask, then choose the conversion options. Adaptive
   spline output is the default for editable round boundaries, sampled spline keeps the older quick fixed-stride behavior
   for noisy segmentations, and polygon output uses a Douglas-Peucker-style tolerance when you need a straight-edge
   approximation.
3. **Switch to ROI mode**: ROI toolbar drop-down → ROI.
4. **Inspect imported ROI**: select the ROI object to view overlays.
5. **Refine with spline tool**:
   1. Choose Spline tool.
   2. Draw adjustments around edges.
   3. Use Cut tool to split the ROI if necessary.
6. **Check in 3D**: open the 3D window, ensure ROI alias is visible (e.g., as a surface overlay).
7. **Export mask**: **File → To Mask Image...** and choose output filename.
8. **Save ROI object**: Save or Save As to persist edits.

### 9.3 Build a 3D Animation for Presentation

1. **Prepare a clean scene**
   - Load your objects (images/meshes/SWC/etc.), set visibility, shading, and global cuts.
   - Open the 3D window (**View → Open 3D Window**) and confirm you can navigate smoothly.
   - Save the base scene (`File → Save Scene...`) so you can always return to a known starting state.

2. **Create the animation**
   - In the 3D window: **Animation → Make 3D Animation**.
   - Give it a descriptive name (e.g., “Presentation”).

3. **Open the animation editor**
   - In **Objects Manager**, find the new 3D animation item and **double-click** it.
   - The animation editor appears in the bottom **Edit and Output** dock.

4. **Set duration + baseline**
   - Set **Duration** to your desired length (e.g., 10–30 seconds).
   - Ensure **Current Time = 0.0**.
   - Adjust the scene to your desired starting look (camera framing, visibility, lighting, transparency method).
   - Press **Save Key Frame** to capture a deterministic baseline at `t = 0.0`.

5. **Author “beats” using Save Key Frame**
   - Move **Current Time** to the next beat (e.g., `t = 3.0`).
   - Make changes in the scene:
     - Use trackball navigation (section 6.2).
     - Use **Global View Setting → Camera Control** for precise framing:
       - **Focuses on Objects...** for tight shots,
       - **Camera Points to Objects...** to shift the look-at point,
       - **XY/XZ/YZ** and **Flip** for clean orthogonal views.
     - Adjust per-object parameters in **Object View Setting** (opacity/transform/colormap/cuts).
   - Press **Save Key Frame** again to capture the full scene state at that time.
   - Repeat for all beats in your timeline.

6. **For a complete 360° orbit, add quarter-turn keys**
   - Select the animation object and keep **Object View Setting → Animation3D → Camera Interpolation Method** set to
     **Center**.
   - Save the starting camera at the orbit's start time.
   - At 25%, 50%, 75%, and 100% of the orbit duration, click **Global View Setting → Camera Control → Azimuth
     Camera** with `90°` (use `-90°` for the other direction), then press **Save Key Frame** after each turn.
   - Use the same sign for all four quarter turns. The first and last camera orientations of a full revolution are
     identical, so start/end keys alone contain no complete-turn direction; the intermediate keys make the intended
     path unambiguous.

7. **Preview + refine**
   - Use **Play/Pause** and **Reverse Play/Pause** in the editor to preview motion.
   - If motion feels too abrupt:
     - Edit key **Type (easing)** by double-clicking a key (try `InOutQuad` for smooth transitions).
     - Add more keys between beats (right-click a track row → **Add Key Here**).
     - Drag keys to fine-tune timing (snap-free; uses continuous seconds).

8. **Keep the timeline readable**
   - Expand an object to see its tracks; use **Show All ...** only when you need to keyframe rarely-used parameters.
   - Use **Remove Redundant Keys** after you are happy with the look to remove “no-op” keys and reduce clutter.

9. **Export**
   - In the timeline toolbar, click the **camcorder icon** to open the export panel (section 8.3).
   - Export a video (e.g., 1920×1080 @ 30 fps), then review it outside Atlas.

### 9.4 Generate High-Resolution Stereo Captures

1. **Open animation or static scene** in 3D window.
2. **Capture dock**: enable “Capture Stereo Image”.
3. **Set custom resolution**: choose e.g., 4096×4096.
4. **Enable tiling**: set tile size to 2048, border 32.
5. **Capture**: start capture and monitor progress.
6. **Post-process**: combine left/right images as needed or keep the stereo pair (Half or Full side-by-side).

### 9.5 Batch Export Animations via CLI

1. **Prepare a script** that iterates over animation files.
2. **Call Atlas** with CLI flags for each file. Example (bash):
   ```bash
   for anim in animations/*.animation3d; do
     base=$(basename "$anim" .animation3d)
     ./atlas \
       --run_export_3d_animation \
       --filename "$anim" \
       --output_filename "renders/${base}.mp4" \
       --output_fps 24 \
       --output_start_frame 0 \
       --output_end_frame 600 \
       --output_width 3840 \
       --output_height 2160
   done
   ```
3. **Check logs** after each run for errors.
4. **Check the process exit code** in your script or scheduler. Headless export returns a non-zero status on failure.
5. **Review outputs**: verify video files (or frame folders if using image sequence mode).

---

## 10. Configuration, Logs, and Maintenance

### 10.1 Configure via Flag File

Atlas supports a flag-based configuration file that lets you tweak performance, memory, and debugging behavior without rebuilding the application.

- Structured editor: use **Edit → Settings...** to edit the supported settings in a GUI. On macOS, this action may appear in the standard application menu instead of Edit. Saving creates `user_settings_flagfile.txt` if it does not already exist.
- Open location: use **Edit → Settings...**, then click **Open Config Folder**.
- Direct text editing: use **Edit → Settings...**, then click **Edit Config Flag File...** to open `user_settings_flagfile.txt` in your default external editor.
- Edit format: use one flag per line with `--name=value`. Lines starting with `#` are comments; blank lines are allowed. String-list flags use Abseil's comma-separated format, for example `--use_gpu_devices=0,1`; optional path/string flags use an empty value to mean "unset" or "auto". Choice flags accept documented values case-insensitively, such as `vulkan`, `curl`, or `no_proxy`, and Atlas writes them back in canonical lowercase form.
- Custom unmanaged flags: Atlas Settings preserves the dedicated manual block in the file. Put custom flags there if Atlas does not expose them in the dialog.
- Reset to defaults: in **Edit → Settings...**, use **Reset to Defaults** and then **Save** to rewrite the managed settings back to their compiled defaults. On macOS, open the same dialog from the standard application menu if Settings is not shown under Edit.
- Apply changes: use **Save and Restart** in the Settings dialog, or save and restart Atlas manually. Flags are read at startup. If a value is invalid or misspelled, it will not be applied—check the startup logs for any parse errors.

Examples

```text
# Enable OpenGL debugging (slower; use when diagnosing issues)
--atlas_debug_opengl=true

# Use OpenGL for this session
--atlas_default_render_backend=opengl

# Optional Vulkan device list. A Vulkan canvas prepends its canonical device
# when omitted; headless fixed-size scene capture uses the list exactly.
--atlas_vk_multi_device_tile_worker_indices=0,1

# Switch remote Neuroglancer HTTP transport for comparison/debugging
--atlas_http_backend=curl

# Vulkan validation/diagnostics
--atlas_debug_vulkan=true

# Vulkan export memory cap for Atlas-owned device-local residency
--atlas_vk_residency_budget_bytes=4294967296

# Allow more paging rounds per visible volume channel
--atlas_volume_rendering_maximum_round=200

# Increase log verbosity
--v=1
```

Use the flag file for persistent changes or [command-line flags](#122-command-line-flags) for a single run.

#### Image cache memory

The defaults favor fast rendering of large images. The image cache and image-region cache
can each use up to 30% of RAM as needed. Atlas can release cached tiles when memory runs low.

To leave more memory for other applications, lower either limit in **Settings → Memory & Cache**.
Smaller caches can make revisiting the same areas slower.

### 10.2 Log Files and Diagnostics

1. **Open log folder**: **Help → Open Log Folder**. Each run generates timestamped logs.
2. **Increase verbosity**: launch Atlas with `--v=1` for detailed logging.
3. **High-volume logging**: `--atlas_log_always_flush_files=false` reduces file-log overhead by buffering INFO/VLOG file
   writes. Warnings, errors, fatal logs, explicit flushes, and shutdown still flush file logs.
4. **Debug-oriented builds** may provide additional diagnostic lines beyond the standard release logs.

### 10.3 Updating and Multiple Instances

- **Updates**: save your work, then choose **Help → Check for Updates...**. Installer-based distributions launch the
  bundled **MaintenanceTool** directly in updater mode. Continue through the available component updates and close
  Atlas if the updater asks you to release installed files. If MaintenanceTool updates or restarts itself before it
  updates Atlas, run **Check for Updates...** again and continue until no Atlas update remains.
- **Updater not found**: source builds and some manually copied distributions do not include MaintenanceTool. If Atlas
  reports **Could not find updater**, update using the same package, installer, or source-build process you originally
  used instead.
- **Multiple instances (macOS)**: from the dock icon, choose **Open Additional Instance of Atlas**.
- **Scene RPC port**: Atlas reserves `127.0.0.1:50051` for the live Scene RPC server. To intentionally expose Scene RPC on all
  interfaces, launch Atlas with `--atlas_scene_rpc_bind_all_interfaces=true`. If another Atlas instance or process is already
  using the selected port, the GUI still launches but Scene RPC is disabled for that instance; check the startup log for the
  bind failure.
- **Desktop entry (Linux)**: create a launcher for easy access.

---

## 11. Troubleshooting and FAQ

### 11.1 Common Errors and Fixes

| Symptom | Likely Cause | Resolution |
| --- | --- | --- |
| “Can not read file ...” | Unsupported format or missing file | Validate path, convert format, or ensure file exists. |
| Empty 3D window after opening a scene | The scene may contain only 2D objects | Check the Objects Manager and use the 2D window to view those objects. |
| 3D window fails to open | GPU initialization error | Update GPU drivers, verify OpenGL/Vulkan support, and check the startup logs for renderer initialization errors. |
| Runtime switch to Vulkan reports an initialization error | No compatible Vulkan context or device could be created | Atlas keeps OpenGL active and restores the Render Backend selection; review the reported driver/device error before retrying. |
| Multi-device Vulkan setup reports an error and the 3D view continues on one device | The selection is invalid, duplicated, incompatible, unavailable, or unsupported by the active canvas build; an interactive worker may also have failed | Check the reported error and the preference-sorted device indices. After changing the device list, close and reopen the 3D window. |
| Exported animations missing frames | Out-of-disk space or canceled job | Increase disk space, rerun export, check progress log. |
| Full-resolution render never starts | Insufficient GPU memory or aggressive cuts | Reduce `atlas_image_block_size`, limit visible region, disable other full-res objects. |

### 11.2 Performance Tuning

1. Use aliases to isolate high-quality rendering to specific objects.
2. Apply global cuts to remove out-of-view data.
3. Adjust sampling rates and switch to MIP or Local MIP when real-time performance is needed.
4. In headless mode, use `--limit_memory_usage_in_gb_to` to set Atlas' host-memory sizing budget for caches and export
   concurrency.
5. Disable unnecessary transparency techniques when not needed.

### 11.3 Rendering Quality Tips

1. Choose a [transparency method](#transparency-lighting-and-fog) suited to the geometry and available GPU memory.
2. Increase **Sampling Rate** for smoother Direct Volume Rendering. Lower values can render faster but miss fine details.
3. For EM datasets with dark zero-value background, use **Apply EM Preset** in **Object View Setting** so empty areas become transparent in both slice and volume rendering, and the 3D image object switches to **Direct Volume Rendering**.
4. Use tiled exports for extremely high resolutions to avoid GPU texture limits.
5. For perspective stereo, aim the camera at the subject you want to appear at screen depth. Closer objects appear in front of the screen and farther objects appear behind it.

---

## 12. Reference Appendix

### 12.1 Keyboard and Mouse Shortcuts

Use **Help → Shortcuts** in either the 2D or 3D window to open this section directly.

| Context | Action | Shortcut |
| --- | --- | --- |
| 2D | Zoom in (around cursor when mouse is over view) | `Ctrl/Cmd` + `=` (or `+`); `=` / `+` also work when the 2D window has focus |
| 2D | Zoom out (around cursor when mouse is over view) | `Ctrl/Cmd` + `-`; `-` also works when the 2D window has focus |
| 2D | Fit into window | View → Fit Into Window (toolbar; no default shortcut) |
| 2D | Pan / scroll | Mouse wheel scroll, or Scroll Hand Drag mode + left-drag |
| 2D | Slice step (Normal View only) | `Left` / `Right` |
| 2D (ROI) | Close polygon/spline | Double-click (or click the starting marker) |
| 2D (ROI) | Undo last point while drawing | `Esc` |
| 2D (ROI) | Delete selected control points | `Delete` or `Backspace` |
| 2D (ROI) | Rotate selected control points (+1°) | `Ctrl+R` (around last clicked point) |
| 2D (ROI) | Rotate selected control points (−1°) | `Ctrl+Alt+R` (around last clicked point) |
| 2D | Rubber band select | Rubber Band Drag mode |
| 2D | Copy | `Ctrl/Cmd+C` |
| 2D | Paste (at last left-clicked point) | `Ctrl/Cmd+V` |
| 3D | Orbit (trackball rotate) | Left drag (or `Ctrl` + left drag) |
| 3D | Pan (trackball shift) | `Shift` + left drag |
| 3D | Dolly (trackball zoom) | Mouse wheel scroll |
| 3D | Zoom in/out (menu) | `Ctrl/Cmd` + `=` / `-`; `=` / `+` / `-` also trigger the window zoom actions |
| 3D | Roll | `Alt` + left drag |
| 3D | Rotate (keyboard nudge) | `Ctrl` + arrow keys *(may require numeric keypad)* |
| 3D | Pan (keyboard nudge) | `Shift` + arrow keys *(may require numeric keypad)* |
| 3D | Roll (keyboard nudge) | `Alt` + Left/Right *(may require numeric keypad)* |
| 3D | Rotate selected object | `Alt+X/Y/Z`, `Alt+Shift+X/Y/Z` |
| 3D | Reset camera | Toolbar or menu |
| Animation | Save key frame | `Ctrl+K` |
| Animation | Delete selected keys | `Delete` or `Backspace` |
| Global | Undo / Redo | `Ctrl/Cmd+Z`, `Ctrl/Cmd+Shift+Z` |
| Global | Delete selected objects | `Delete` or `Backspace` |

### 12.2 Command-Line Flags

| Flag | Description |
| --- | --- |
| `--atlas_block_scene_3d_apply` | Block scene loading until 3D view settings finish applying. |
| `--atlas_run_paged_sampling_probe` | Run the [numerical probe](PAGED_SAMPLING_TEST.md#isolate-the-numerical-probe) for the selected rendering backend and exit. Skips the saved settings flagfile. |
| `--atlas_paged_sampling_report` | Required path to a new JSON file for the probe results. |
| `--atlas_diagnostic_log` | Write a probe, export or schema dump log to a new file. Skips the saved settings flagfile for this invocation. |
| `--run_export_3d_animation` | Enter headless animation export mode; requires accompanying export flags and returns non-zero on export failure. |
| `--run_export_3d_scene` | Enter headless single-frame scene export mode; reuses the shared export filename/size flags and returns non-zero on export failure. |
| `--atlas_http_backend` | Select remote-dataset HTTP transport: `proxygen` or `curl`. |
| `--atlas_http_ca_bundle` | Override the PEM CA bundle used for HTTPS remote-dataset requests. |
| `--atlas_http_windows_trust_source` | On Windows, choose the default HTTPS trust source shared by both HTTP backends: `auto`, `windows_store`, or `bundled_pem`. |
| `--atlas_s3_auth` | S3 credential policy: `auto` signs requests when credentials are available and reads anonymously otherwise; `anonymous` reads anonymously; `required` signs requests and fails if credentials are unavailable. |
| `--atlas_s3_profile` | AWS profile used for S3 remote datasets. Empty uses `AWS_PROFILE`, then `default`. Standard AWS environment variables take precedence over profile/config values. Region, endpoint URL, service-specific S3 endpoint URL, and `s3.addressing_style` come from AWS profile/config data. |
| `--atlas_gcs_auth` | GCS credential policy: `auto` uses `--atlas_gcs_bearer_token_file` when configured and reads anonymously when no token file is configured; `anonymous` reads anonymously; `required` requires a readable token file. |
| `--atlas_gcs_bearer_token_file` | Path to a file containing a GCS OAuth bearer token for private remote datasets. |
| `--filename` | Input path for headless export (`.animation3d` for animation export, `.scene` for scene export). |
| `--atlas_default_render_backend` | Choose `vulkan` or `opengl` for startup. Ordinary exports can fall back to OpenGL. Exports requesting Vulkan devices or worker reports stop if Vulkan cannot start. For Linux EGL device IDs, select `opengl` explicitly. |
| `--output_filename` | Output path (`.mp4`/video for animation export, image path for scene export). |
| `--output_fps`, `--output_start_frame`, `--output_end_frame` | Output frame timing. |
| `--output_width`, `--output_height` | Frame size. |
| `--overwrite` | Allow replacing the final video or scene-image target. Animation frame PNGs in an explicit image folder are replaced when their frame numbers are rendered, independently of this flag. |
| `--output_image_folder_name` | Directory for per-frame exports. |
| `--skip_video_compression` | Render frames only and skip final video encoding. Requires an explicit `--output_image_folder_name`; the video target is not created or replaced. |
| `--output_image_name_prefix`, `--output_image_name_field_width` | Control image sequence naming. |
| `--atlas_volume_rendering_maximum_round` | Positive paging limit per visible volume channel and eye, default 100. Atlas saves the accumulated result when it reaches the limit. |
| `--output_tile_size`, `--output_tile_border` | Enable tiled rendering for high-resolution outputs. Animation export defaults to `1080`/`64`. Use `512`/`64` for huge out-of-core or low-VRAM exports where smaller tiles improve page-cache reuse. Scene export uses its built-in still-image defaults unless either flag is provided explicitly. |
| `--limit_memory_usage_in_gb_to` | Set Atlas' host-memory sizing budget in GiB. The default value of zero uses detected-memory sizing in each process. Multi-process animation divides an explicitly supplied total among active render workers. |
| `--atlas_vk_paging_upload_batch_bytes` | Target staging space per Vulkan upload for paged or packed volumes. The default is 16 MiB (16777216 bytes). Smaller values can reduce temporary memory use at the cost of more GPU waits. Each batch transfers at least one padded brick or one packed XY plane, even when set to zero. |
| `--atlas_vk_partial_page_table` | By default, Vulkan updates only the changed parts of the page table when possible. Set to `false` to test full uploads if you encounter rendering or performance problems. |
| `--atlas_vk_log_paging_memory` | Log Vulkan paging transfer times, byte counts, shared host image memory and device residency after each fill. This diagnostic scans the caches and can slow rendering. Off by default. |
| `--atlas_vk_residency_budget_bytes` | Limit the device-local memory Atlas uses for Vulkan. Lower limits can slow exports. For complex transparent scenes, Atlas may render smaller regions to keep the requested quality. If the required resources still cannot fit, the export stops with an error. |
| `--atlas_vk_device_index` | Prefer a Vulkan adapter by its preference-sorted startup index; `-1` uses automatic selection. Otherwise equal-ranked adapters use device UUID as the stable final tie-break. Atlas uses a compatible preferred adapter exactly. Invalid, out-of-range, or incompatible values log a warning and fall back to the first fully compatible Vulkan adapter. |
| `--atlas_vk_multi_device_tile_worker_indices` | Comma-separated preference-sorted Vulkan indices for the canonical engine's optional private multi-device pool, for example `0,1`. A Vulkan 3D window reads the list when that window is created. For this canvas path, a nonempty list that omits the independently selected canonical device is normalized by prepending it; a list already containing it keeps its order. The effective set must contain at least two distinct compatible physical devices and receives one stable mono region per device. Close and reopen the window to apply a changed list. Generic and headless multi-tile fixed-size scene capture keeps the supplied list exact and dynamically distributes export tiles; its canonical adapter participates only when explicitly listed. Unavailable, incompatible, duplicate-index, or duplicate-device selections are rejected, and every noncanonical adapter owns a private engine/rendering thread. Empty keeps direct rendering. The flag does not route animation or OpenGL rendering. |
| `--atlas_perf_mode` | Vulkan performance collection mode: `off` disables collector timing/scopes/output while retaining the render-frame identity required for resource and presentation ordering; `light` records top-level submission/pass metrics (default), and `full` also records nested GPU scopes. |
| `--use_gpu_devices` | Specify comma-separated backend device indices, for example `0,1`. Vulkan animation export supports the list on macOS, Windows, and Linux and uses one single-device process per nonempty frame range; multi-range exports launch child processes. Values are preference-sorted Vulkan indices passed as `--atlas_vk_device_index` preferences. Rejected preferences warn and use automatic selection, which can place multiple workers on the same adapter. OpenGL animation values are EGL device IDs and are Linux-only. Scene export keeps its Linux-only, exactly-one-value canonical-device behavior; use `--atlas_vk_multi_device_tile_worker_indices` for the separate in-process Vulkan tiled-capture device set. Empty retains the direct one-process path. |
| `--animation_gpu_device_frame_weights` | Optional comma-separated positive integer frame shares corresponding one-to-one with `--use_gpu_devices` during multi-process animation export, for example `2,1`. Empty keeps balanced adjacent frame ranges. Each active device still owns one persistent adjacent range; weights do not distribute animation frames through scene tile workers. |
| `--animation_worker_report_directory` | Write one JSON report per successful animation rendering process with the requested and actual adapter, frame range and timings. Requires Vulkan throughout the animation. Empty disables reporting. |
| `--__use_EGL` | Force EGL context creation (Linux headless). |
| `--v=LEVEL` | Adjust log verbosity; `--v=1` prints additional diagnostics. |

### 12.3 File Format Support at a Glance

Use this section as the central lookup for files Atlas can open/import, plus Atlas-native workflow files it can save. Extension checks are case-insensitive. Some suffixes, such as `.raw`, `.xml`, `.txt`, and `.zip`, are shared by unrelated formats; Atlas chooses the reader from the action you used, the object type, reader priority, and the file content when a reader can probe it.

The complete extension inventory below is generated from the Release build with:

```bash
Atlas --run_dump_animation3d_schema --dump_output_dir <dir>
```

The command writes `supported_file_formats.json` beside the animation schema.

#### Lookup Workflow

1. Search this section for the extension, including the leading dot.
2. Check the workflow and implementation tables first; they explain which object type owns the format and what support path Atlas uses.
3. If the extension only appears in the generated inventory, treat it as dependency-backed support. Load support can still depend on the exact container variant, codecs, sidecar files, and metadata layout.
4. When a file does not open, check the Atlas log. The log records which document or reader rejected the file and usually contains the dependency error message.

#### Searchable Format Name Index

The tables below include the common names, vendor names, and aliases users usually search for. The generated extension inventory remains the exact suffix list for this build.

**Images, volumes, microscopy, and scientific data**

| Search name | Extensions | What it usually contains | Atlas support notes |
| --- | --- | --- | --- |
| TIFF, Tagged Image File Format, BigTIFF | `.tif`, `.tiff`, `.btf`, `.tf2`, `.tf8` | General raster images, image stacks, microscopy and whole-slide data. BigTIFF is the large-file variant. | Native Atlas TIFF handles `.tif`/`.tiff` with tiled and stripped region reads; non-OME BigTIFF suffixes may route through dependency readers. |
| OME-TIFF, Open Microscopy Environment TIFF | `.ome.tif`, `.ome.tiff`, `.ome.tf2`, `.ome.tf8`, `.ome.btf` | TIFF pixels plus OME-XML acquisition and dimension metadata. | Native Atlas reader/writer. Atlas writes tiled pyramidal OME-TIFF with SubIFD overviews and BigTIFF when required. |
| OME-XML companion metadata | `.ome.xml`, `.companion.ome`, `.ome` | OME metadata files that may accompany pixel data. | Dependency-backed; usually useful only with the related image files present. |
| Zeiss LSM, Laser Scanning Microscope | `.lsm` | Zeiss confocal microscopy stacks in a TIFF-derived container. | Native Atlas reader. |
| Zeiss CZI, Carl Zeiss Image | `.czi` | Zeiss microscopy scenes and tiled pyramids, including Zstd compression and valid-pixel masks. | Native reader first; Bio-Formats fallback can cover additional variants. |
| Zeiss AxioVision ZVI | `.zvi` | Zeiss AxioVision microscopy images. | Bio-Formats-backed. |
| Leica LIF, LOF, XLEF | `.lif`, `.lof`, `.xlef`, `.lei` | Leica microscope project/image containers and sidecar metadata. | Native reader for `.lif`/`.lof`/`.xlef`; Bio-Formats fallback. Keep related sidecar files together. |
| Vaa3D compressed stack | `.v3dpbd` | Unsigned 8-bit and 16-bit volumes. | Native Atlas reader. |
| Vaa3D raw, V3DRAW | `.v3draw`, `.raw` | Minimal XYZCT raw stacks used by Vaa3D and neuron-imaging workflows. | Native Atlas reader/writer. |
| HDF5, HDF, Atlas NIM | `.h5`, `.hdf`, `.nim` | Hierarchical/chunked array storage. `.nim` is Atlas image-pack storage. | Native Atlas HDF5 for `.h5`/`.nim`; dependency readers may also expose HDF-based scientific formats. |
| MetaImage, Kitware MetaImage | `.mha`, `.mhd` | Medical/scientific volume format. `.mha` is usually single-file; `.mhd` usually references a raw sidecar. | Native Atlas MetaImage and ITK ImageIO support. Keep `.mhd` sidecar payloads with the header. |
| NIfTI, Neuroimaging Informatics Technology Initiative | `.nii`, `.nii.gz` | Neuroimaging volumes with orientation and voxel metadata. | ITK-backed. |
| NRRD, Nearly Raw Raster Data, NHDR | `.nrrd`, `.nhdr` | Scientific/medical arrays with explicit axis and spacing metadata. | ITK-backed. Keep detached raw payloads beside `.nhdr` headers. |
| MRC, MRCS, CCP4 electron microscopy map | `.mrc`, `.mrcs` | Electron microscopy and structural biology volumes. | ITK-backed or Bio-Formats-backed depending on file variant. |
| MINC, Medical Imaging NetCDF | `.mnc` | Medical imaging volume format based on NetCDF/HDF. | ITK-backed. |
| DICOM | `.dcm`, `.dicom`, `.dic` | Medical imaging slices or series. | Dependency-backed when DICOM ImageIO support is enabled; series handling depends on how the files are grouped. |
| Analyze 7.5 | `.hdr`, `.img`, `.img.gz` | Legacy paired medical image header/data files. | ITK-backed. `.hdr`/`.img` are ambiguous and may also be used by other formats. |
| Amira, AmiraMesh | `.am`, `.amiramesh` | Scientific visualization volumes, meshes, or fields. | Dependency-backed. |
| FITS, Flexible Image Transport System | `.fits`, `.fts` | Astronomy/scientific image arrays. | Dependency-backed. |
| PNG, Portable Network Graphics | `.png` | Lossless 2D raster images. | Native Atlas reader/writer; also dependency-backed in some paths. |
| JPEG, JPG, JFIF | `.jpg`, `.jpeg`, `.jpe`, `.jif` | 2D raster images and previews, including 8-bit JPEG, 12-bit lossy JPEG, and 16-bit lossless JPEG. | Native Atlas JPEG reader/writer. Avoid 8-bit and 12-bit JPEG for quantitative source volumes because those modes are lossy; 16-bit Atlas JPEG output uses the lossless JPEG process. |
| JPEG 2000 | `.jp2`, `.j2k`, `.j2c`, `.jpf`, `.jpx`, `.j2ki`, `.j2kr` | Wavelet-compressed 2D images and microscopy tiles. | Dependency-backed. Codec support can vary by build. |
| JPEG XR, Windows Media Photo, HD Photo | `.jxr`, `.wdp`, `.hdp` | Microsoft JPEG XR/HD Photo images. | Native Atlas JPEG XR reader/writer and dependency fallback. |
| OpenEXR | `.exr` | High-dynamic-range raster images. | OpenImageIO-backed. |
| Radiance HDR, RGBE | `.hdr` | High-dynamic-range raster images. | OpenImageIO-backed; `.hdr` is also used by Analyze medical images. |
| WebP | `.webp` | Web raster image format with lossy or lossless compression. | OpenImageIO-backed. |
| GIF | `.gif` | Palette-based 2D images or simple animations. | OpenImageIO-backed; animated frames load as the image time dimension. |
| BMP, DIB | `.bmp`, `.dib` | Windows bitmap images. | OpenImageIO-backed and sometimes ITK-backed. |
| TGA, TARGA | `.tga`, `.targa` | Truevision Targa raster images. | OpenImageIO-backed. |
| Photoshop PSD | `.psd` | Adobe Photoshop layered image container. | OpenImageIO-backed; layer semantics are flattened or limited by the dependency reader. |
| Portable anymap, PBM, PGM, PPM | `.pbm`, `.pgm`, `.ppm` | Simple grayscale or RGB raster images. | OpenImageIO-backed. |
| Icon, ICO | `.ico` | Windows icon images. | OpenImageIO-backed when supported by the installed OpenImageIO plugins. |
| DirectDraw Surface, DDS | `.dds` | GPU-oriented texture container. | OpenImageIO-backed when supported by the installed OpenImageIO plugins. |
| Macintosh PICT | `.pct`, `.pict`, `.pic` | Legacy Macintosh raster/vector image container. | Dependency-backed; `.pic` is ambiguous and also appears in microscopy contexts. |
| Camera RAW | `.arw`, `.bay`, `.cr2`, `.crw`, `.dcr`, `.dng`, `.erf`, `.fff`, `.k25`, `.kdc`, `.mos`, `.mrw`, `.nef`, `.nrw`, `.orf`, `.pef`, `.raf`, `.raw`, `.rw2`, `.rwz`, `.sr2`, `.srf`, `.x3f` | Digital camera sensor files from Sony, Canon, Kodak, Adobe DNG, Epson, Hasselblad, Leaf/Mamiya, Minolta, Nikon, Olympus, Pentax, Fujifilm, Panasonic, Sigma, and related cameras. | OpenImageIO/LibRaw-backed read support; these are usually 2D photographs rather than microscopy volumes. |
| Nikon NIS-Elements ND2 | `.nd2` | Nikon microscopy acquisition container with channels, timepoints, Z stacks, and metadata. | Bio-Formats-backed. |
| Olympus OIB, OIF, OIR, VSI | `.oib`, `.oif`, `.oir`, `.vsi` | Olympus microscopy and slide-scanner formats. | Bio-Formats-backed. Keep OIF/VSI companion folders/files together. |
| Imaris IMS | `.ims` | Bitplane Imaris multi-resolution microscopy container. | Bio-Formats-backed. |
| Aperio SVS | `.svs` | Aperio/Leica whole-slide image TIFF variant. | Bio-Formats-backed. |
| Hamamatsu NDPI, NDPIS, VMS | `.ndpi`, `.ndpis`, `.vms` | Hamamatsu whole-slide image formats and metadata. | Bio-Formats-backed. Keep related sidecars together. |
| QPTIFF, Quantitative Pathology TIFF | `.qptiff` | Multiplexed or whole-slide TIFF variant used by pathology/imaging systems. | Bio-Formats-backed. |
| DeltaVision DV, Applied Precision R3D | `.dv`, `.r3d`, `.r3d.log`, `.r3d_d3d` | Deconvolution/microscopy acquisition formats. | Bio-Formats-backed. |
| MetaMorph, Molecular Devices STK/ND | `.stk`, `.nd` | MetaMorph image stacks and acquisition metadata. | Bio-Formats-backed. Sidecar files can be required. |
| Image Cytometry Standard, ICS/IDS | `.ics`, `.ids` | Microscopy image data and metadata, often split into header/data files. | Bio-Formats-backed. Keep `.ics` and `.ids` pairs together. |
| Gatan DigitalMicrograph | `.dm2`, `.dm3`, `.dm4` | Electron microscopy image formats. | Bio-Formats-backed. |
| Openlab | `.liff`, `.lim` | Openlab microscopy images. | Bio-Formats-backed. |
| CellH5 | `.ch5` | HDF5-based cell-imaging/analysis data. | Bio-Formats-backed. |
| SlideBook | `.sld`, `.sldy`, `.sldyz` | 3i SlideBook microscopy datasets. | Bio-Formats-backed. |
| CellSens, ScanR, microscopy scanner exports | `.scan`, `.vsi` | Microscope acquisition or slide-scanner exports. | Bio-Formats-backed; exact behavior depends on the vendor layout and sidecars. |

**Mesh and geometry names**

| Search name | Extensions | What it usually contains | Atlas support notes |
| --- | --- | --- | --- |
| Wavefront OBJ | `.obj` | Polygon meshes; materials are commonly stored in sidecar `.mtl` files. | Assimp-backed import. |
| Stanford PLY, Polygon File Format | `.ply` | Triangle/point meshes with optional vertex colors and normals. | Assimp-backed import. |
| STL, Stereolithography | `.stl` | Triangle meshes for CAD/3D printing; usually no color or material metadata. | Assimp-backed import. |
| OFF, Object File Format | `.off` | Simple polygon mesh format. | Assimp-backed import. |
| COLLADA | `.dae` | Scene/asset exchange format with geometry and materials. | Assimp-backed import; Atlas keeps the renderable mesh data it needs. |
| glTF, GL Transmission Format, binary GLB | `.gltf`, `.glb` | Modern 3D asset format with geometry, materials, and textures. | Assimp-backed import; complex material features may be simplified for Atlas rendering. |
| Autodesk FBX | `.fbx` | 3D asset interchange format with geometry, materials, and animation data. | Assimp-backed import; Atlas imports mesh geometry. |
| 3D Studio | `.3ds` | Legacy Autodesk 3D Studio mesh format. | Assimp-backed import. |
| 3D Manufacturing Format | `.3mf` | 3D printing/manufacturing geometry package. | Assimp-backed import. |
| Additive Manufacturing File | `.amf` | XML-based 3D printing/manufacturing geometry. | Assimp-backed import. |
| AutoCAD DXF | `.dxf` | CAD drawing/exchange format. | Assimp-backed import for supported mesh-like content. |
| STEP, STP | `.step`, `.stp` | CAD exchange format. | Assimp-backed import when the Assimp build includes STEP support; conversion to renderable mesh may be limited by source content. |
| IFC, Industry Foundation Classes | `.ifc`, `.ifczip` | Building information modeling geometry and metadata. | Assimp-backed import; Atlas uses renderable geometry. |
| DirectX X | `.x` | Legacy DirectX mesh format. | Assimp-backed import. |
| X3D, Extensible 3D | `.x3d`, `.x3db` | XML/binary successor to VRML. | Assimp-backed import. |
| AC3D | `.ac`, `.ac3d`, `.acc` | AC3D model files. | Assimp-backed import. |
| Blender | `.blend` | Blender project files. | Assimp lists this extension, but upstream support is fragile/deprecated; exporting from Blender to OBJ, PLY, STL, or glTF is usually more reliable. |
| BVH, Biovision Hierarchy | `.bvh` | Skeleton/motion hierarchy data. | Assimp-backed; Atlas only uses geometry-like content that maps to its mesh model. |
| Quake/id Tech game formats | `.bsp`, `.md2`, `.md3`, `.md5anim`, `.md5camera`, `.md5mesh`, `.mdc`, `.pk3`, `.q3o`, `.q3s` | Game-engine mesh, map, and animation formats. | Assimp-backed; Atlas imports renderable mesh data where available. |
| LightWave | `.lwo`, `.lws` | LightWave object and scene files. | Assimp-backed import. |
| Modo | `.lxo` | Luxology Modo scene/model files. | Assimp-backed import. |
| MilkShape 3D | `.ms3d` | Legacy game/modeling mesh format. | Assimp-backed import. |
| Ogre XML mesh | `.mesh`, `.mesh.xml` | Ogre engine mesh data. | Assimp-backed import. |
| OpenGEX | `.ogex` | Open Game Engine Exchange format. | Assimp-backed import. |
| Irrlicht | `.irr`, `.irrmesh` | Irrlicht scene and mesh formats. | Assimp-backed import. |
| PMX, MikuMikuDance | `.pmx` | MikuMikuDance model format. | Assimp-backed import. |
| VRM | `.vrm` | Humanoid avatar format based on glTF. | Assimp-backed import for supported geometry. |
| XGL, ZGL | `.xgl`, `.zgl` | Legacy XML-based 3D geometry formats. | Assimp-backed import. |
| ZAE, compressed COLLADA | `.zae` | ZIP-packaged COLLADA assets. | Assimp-backed import. |
| Atlas mesh, VTK PolyData, Neuroglancer precomputed mesh | `.msh`, `.vtp`, `.precomputed_mesh` | Atlas/pipeline mesh data, VTK XML PolyData, and Neuroglancer-style mesh payloads. | Atlas native readers. |

#### Atlas Workflow Files

| Format | Extensions | Description and notes |
| --- | --- | --- |
| Scene | `.scene` | Atlas workspace JSON. Stores loaded object references plus 2D/3D view state, camera settings, and per-object display state. Use this when you want to reopen a working layout rather than export data pixels or geometry. |
| 2D animation | `.animation2d` | 2D timeline/key-frame file for scripted 2D exports. |
| 3D animation | `.animation3d` | 3D timeline/key-frame file for interactive or headless 3D animation export. |
| ROI pack | `.nimroi` | Atlas-editable ROI masks. Mask images can also be imported into ROI objects through **Import Mask Image...**. |
| Region annotation | `.reganno` | Atlas region annotation packs. Label images can be imported into region annotations through **Import Label Image...**. |
| Vaa3D project | `.ano` | Use **Load Vaa3D Project...** for image and SWC links. |
| SWC skeleton | `.swc` | Text neuron morphology trees. Standard SWC is a row-based format with optional comment headers and node rows. Atlas avoids duplicate loads for the same resolved source path. |
| Puncta and markers | `.nimp`, `.apo`, `.marker`, `.txt`, `.xyz` | Point catalogs. `.nimp` is Atlas-native; `.apo` and `.marker` are Vaa3D marker formats; `.txt` and `.xyz` are simple point-list imports. |
| SVG overlay | `.svg` | 2D vector overlay loaded through Qt SVG support. |

#### Image and Volume Readers

| Format family | Extensions to look for | Support path | Description and notes |
| --- | --- | --- | --- |
| TIFF and BigTIFF | `.tif`, `.tiff`; dependency-backed non-OME BigTIFF suffixes include `.btf`, `.tf2`, `.tf8` | Atlas native TIFF reader/writer for `.tif` and `.tiff`; dependency fallback for other TIFF suffixes | General 2D/3D TIFF stacks. Native region reads support tiled and stripped pages, so large images can serve requested XY/C windows without loading the whole file. |
| OME-TIFF | `.ome.tif`, `.ome.tiff`, `.ome.tf2`, `.ome.tf8`, `.ome.btf` | Atlas native OME-TIFF reader/writer | OME-XML metadata in TIFF. Atlas writes tiled pyramidal OME-TIFF with SubIFD overviews and uses BigTIFF when required by suffix or size. |
| Zeiss LSM | `.lsm` | Atlas native reader | Zeiss confocal microscopy stacks stored in a TIFF-derived container. |
| Zeiss CZI | `.czi` | Atlas native reader first, Bio-Formats fallback | Zeiss microscopy container. Native support is preferred; Bio-Formats may cover variants not handled natively. |
| Leica containers | `.lif`, `.lof`, `.xlef` | Atlas native reader first, Bio-Formats fallback | Leica project and image containers. Sidecar relationships can matter for some datasets. |
| Vaa3D compressed stack | `.v3dpbd` | Atlas native reader | Supports full stacks and regional reads. |
| Vaa3D raw stack | `.v3draw`, `.raw` | Atlas native reader/writer | Minimal XYZCT raw stack format used by Vaa3D. `.raw` is ambiguous, so use the Vaa3D/image load workflow for these files. |
| HDF5-backed Atlas image | `.nim`, `.h5` | Atlas native HDF5 reader/writer | Atlas image-pack storage backed by HDF5. Useful for chunked internal image data. |
| MetaImage | `.mha`, `.mhd` | Atlas native MetaImage reader and ITK ImageIO | Kitware MetaImage headers/data. `.mha` is single-file; `.mhd` typically references a sidecar raw payload. |
| PNG | `.png` | Atlas native PNG reader/writer and dependency fallbacks | Common 2D image format. For volumetric work, use stacks or a volume-capable container. |
| JPEG | `.jpg`, `.jpeg`, `.jpe`, `.jif` | Atlas JPEG reader and dependency fallbacks | 8-bit and 12-bit lossy JPEG plus 16-bit lossless JPEG. |
| JPEG XR | `.jxr`, `.wdp`, `.hdp` | Atlas native JPEG XR reader and dependency fallbacks | 2D image format also exposed by dependency readers depending on build. |
| ITK scientific/medical formats | Common examples: `.nii`, `.nii.gz`, `.nrrd`, `.nhdr`, `.mha`, `.mhd`, `.mrc`, `.mrcs`, `.mnc`, `.fdf` | ITK ImageIO factories | ITK discovers registered ImageIO factories at runtime. Build configuration controls which factories are present; DICOM-style suffixes appear only when the corresponding ImageIO support is enabled. |
| OpenImageIO general images and camera RAW | Common examples: `.bmp`, `.gif`, `.exr`, `.hdr`, `.webp`, `.psd`, `.tga`, `.jp2`, `.j2k`, `.jxl`, `.pbm`, `.pgm`, `.ppm`, `.arw`, `.cr2`, `.dng`, `.nef`, `.orf`, `.raf`, `.rw2` | OpenImageIO with Atlas-managed codec dependencies | Broad read support for general 2D images and camera RAW-style files. |
| Bio-Formats microscopy and proprietary formats | Common examples: `.czi`, `.lif`, `.nd2`, `.oib`, `.oif`, `.oir`, `.ims`, `.vsi`, `.zvi`, `.svs`, `.qptiff`, `.ndpi`, `.dv`, `.ics`, `.ids` | Bundled Java Bio-Formats bridge | Atlas starts the Java bridge on demand and queries Bio-Formats for its supported reader list. Bio-Formats covers many microscopy/vendor formats and may also probe uncommon or extensionless files by content. Native Atlas readers still run first. |
| Neuroglancer precomputed datasets | URL/directory based | Atlas Neuroglancer precomputed loader | Opens precomputed image and segmentation layers from local paths, HTTP(S), `gs://`, and `s3://` sources. The dataset directory must contain an `info` metadata file. |
| Neuroglancer state | Raw JSON, share links, or JSON URLs | Atlas Neuroglancer state loader | Imports supported image/segmentation precomputed layers from Neuroglancer state JSON. Unsupported layer types are skipped with diagnostics. |

#### Mesh and Geometry Readers

| Format family | Extensions to look for | Support path | Description and notes |
| --- | --- | --- | --- |
| Common triangle meshes | `.obj`, `.ply`, `.stl`, `.off`, `.3ds`, `.dae`, `.fbx`, `.glb`, `.gltf`, `.x3d`, `.3mf`, `.amf` | Assimp importer | General mesh import. Atlas triangulates and normalizes mesh data for rendering; material or animation features from source formats may not map one-to-one. |
| Assimp extended mesh set | See the generated mesh inventory below | Assimp importer | The exact list comes from `Assimp::Importer::GetExtensionList()` in the build. Dependency version and build options can change it. |
| Atlas custom meshes | `.msh`, `.vtp`, `.precomputed_mesh` | Atlas native readers | Atlas-specific or pipeline-specific mesh inputs. `.precomputed_mesh` is used for Neuroglancer-style mesh payloads. |

#### Dependency References

- [Bio-Formats supported formats](https://bio-formats.readthedocs.io/en/stable/formats/index.html) — microscope/vendor format coverage and metadata support.
- [OME-TIFF specification](https://ome-model.readthedocs.io/en/stable/ome-tiff/specification.html) — OME-XML, BigTIFF suffixes, TiffData, and SubIFD pyramid rules.
- [Neuroglancer precomputed format](https://neuroglancer-docs.web.app/datasource/precomputed/index.html) — precomputed volume, mesh, skeleton, annotation, and segment-property dataset layout.
- [Assimp supported file formats](https://github.com/assimp/assimp/blob/master/doc/Fileformats.md) — upstream mesh importer/exporter list.
- [ITK ImageIO file formats](https://docs.itk.org/en/release/learn/faq.html#what-3d-data-file-formats-can-itk-import-and-export) — ImageIO factory model and scientific/medical image formats.
- [OpenImageIO supported formats](https://openimageio.readthedocs.io/en/latest/builtinplugins.html) — general 2D image, HDR, codec, and camera RAW support.
- [SWC specification](https://swc-specification.readthedocs.io/en/latest/swc.html) — neuron morphology text format.
- [Vaa3D `.v3draw` description](https://imagej.net/formats/vaa3d-writer) — minimal XYZCT raw stack format used by Vaa3D.

#### Generated Extension Inventory

This inventory is complete for the generated categories from the current build. Remote URL workflows such as Neuroglancer precomputed are listed above because they are not file-extension driven.

**Images and volumes (291):** `.1sc`, `.2fl`, `.3fr`, `.acff`, `.afi`, `.afm`, `.aiix`, `.aim`, `.aisf`, `.al3d`, `.ali`, `.am`, `.amiramesh`, `.ano`, `.apl`, `.aqproj`, `.arf`, `.arw`, `.atsf`, `.avi`, `.bay`, `.bif`, `.bin`, `.bip`, `.bmp`, `.bmq`, `.btf`, `.c01`, `.cap`, `.cfg`, `.ch5`, `.cif`, `.cine`, `.companion.ome`, `.cr2`, `.crw`, `.cs1`, `.csv`, `.cut`, `.cxd`, `.czi`, `.dat`, `.db`, `.dc2`, `.dcimg`, `.dcm`, `.dcr`, `.dds`, `.df3`, `.dib`, `.dic`, `.dicom`, `.dm2`, `.dm3`, `.dm4`, `.dng`, `.drf`, `.dsc`, `.dti`, `.dv`, `.dv.log`, `.env`, `.eps`, `.epsi`, `.erf`, `.ets`, `.exp`, `.exr`, `.fake`, `.fdf`, `.fff`, `.ffr`, `.fits`, `.flex`, `.fli`, `.frm`, `.fts`, `.g3`, `.gel`, `.gif`, `.grey`, `.h5`, `.hdf`, `.hdp`, `.hdr`, `.hed`, `.his`, `.htd`, `.htm`, `.html`, `.hx`, `.i2i`, `.ia`, `.ico`, `.ics`, `.ids`, `.iff`, `.iiq`, `.im3`, `.ima`, `.img`, `.img.gz`, `.ims`, `.inf`, `.inr`, `.ipl`, `.ipm`, `.ips`, `.ipw`, `.j2c`, `.j2k`, `.j2ki`, `.j2kr`, `.jdce`, `.jif`, `.jng`, `.jp2`, `.jpe`, `.jpeg`, `.jpf`, `.jpg`, `.jpk`, `.jpx`, `.jxr`, `.k25`, `.kc2`, `.kdc`, `.klb`, `.koa`, `.l2d`, `.labels`, `.lbm`, `.lei`, `.lif`, `.liff`, `.lim`, `.lms`, `.lof`, `.log`, `.lsm`, `.lut`, `.map`, `.mdb`, `.mdc`, `.mea`, `.mef`, `.mha`, `.mhd`, `.mnc`, `.mng`, `.mod`, `.mos`, `.mov`, `.mrc`, `.mrcs`, `.mrw`, `.msr`, `.mtb`, `.mvd2`, `.naf`, `.nd`, `.nd2`, `.ndpi`, `.ndpis`, `.nef`, `.nhdr`, `.nia`, `.nii`, `.nii.gz`, `.nim`, `.nrrd`, `.nrw`, `.obf`, `.oib`, `.oif`, `.oir`, `.ome`, `.ome.btf`, `.ome.tf2`, `.ome.tf8`, `.ome.tif`, `.ome.tiff`, `.ome.xml`, `.omp2info`, `.orf`, `.par`, `.pattern`, `.pbm`, `.pcd`, `.pcoraw`, `.pct`, `.pcx`, `.pef`, `.pfm`, `.pgm`, `.pic`, `.pict`, `.png`, `.pnl`, `.ppm`, `.pr3`, `.ps`, `.psd`, `.pst`, `.ptx`, `.pty`, `.pxn`, `.qptiff`, `.qtk`, `.r3d`, `.r3d.log`, `.r3d_d3d`, `.raf`, `.ras`, `.raw`, `.rcpnl`, `.rdc`, `.rec`, `.res`, `.rw2`, `.rwz`, `.scan`, `.scn`, `.sdt`, `.seq`, `.set`, `.sgi`, `.sif`, `.sld`, `.sldy`, `.sldyz`, `.sm2`, `.sm3`, `.spc`, `.spe`, `.spi`, `.spl`, `.sr2`, `.srf`, `.st`, `.sti`, `.stk`, `.stp`, `.svs`, `.sxm`, `.targa`, `.tf2`, `.tf8`, `.tfcyto`, `.tfr`, `.tga`, `.thm`, `.tif`, `.tiff`, `.tim`, `.tnb`, `.top`, `.txm`, `.txrm`, `.txt`, `.v`, `.v3dpbd`, `.v3draw`, `.vff`, `.vms`, `.vsi`, `.vws`, `.wap`, `.wat`, `.wav`, `.wbm`, `.wbmp`, `.wdp`, `.webp`, `.wpi`, `.x3f`, `.xbm`, `.xdce`, `.xlef`, `.xlog`, `.xml`, `.xpm`, `.xqd`, `.xqf`, `.xv`, `.xys`, `.zfp`, `.zfr`, `.zip`, `.zpo`, `.zvi`

**Meshes and geometry (74):** `.3d`, `.3ds`, `.3mf`, `.ac`, `.ac3d`, `.acc`, `.amf`, `.ase`, `.ask`, `.assbin`, `.b3d`, `.blend`, `.bsp`, `.bvh`, `.cob`, `.csm`, `.dae`, `.dxf`, `.enff`, `.fbx`, `.glb`, `.gltf`, `.hmp`, `.ifc`, `.ifczip`, `.iqm`, `.irr`, `.irrmesh`, `.lwo`, `.lws`, `.lxo`, `.md2`, `.md3`, `.md5anim`, `.md5camera`, `.md5mesh`, `.mdc`, `.mdl`, `.mesh`, `.mesh.xml`, `.mot`, `.ms3d`, `.msh`, `.ndo`, `.nff`, `.obj`, `.off`, `.ogex`, `.pk3`, `.ply`, `.pmx`, `.precomputed_mesh`, `.prj`, `.q3o`, `.q3s`, `.raw`, `.scn`, `.sib`, `.smd`, `.step`, `.stl`, `.stp`, `.ter`, `.uc`, `.vrm`, `.vta`, `.vtp`, `.x`, `.x3d`, `.x3db`, `.xgl`, `.xml`, `.zae`, `.zgl`

**SWC skeletons (1):** `.swc`

**Puncta and markers (5):** `.apo`, `.marker`, `.nimp`, `.txt`, `.xyz`

**ROI and region annotations (2):** `.nimroi`, `.reganno`

**Scenes (1):** `.scene`

**SVG overlays (1):** `.svg`

**Animations (2):** `.animation2d`, `.animation3d`

### 12.4 Glossary

- **Alias** – A secondary handle to an object sharing the same data but with independent view settings.
- **Document** – A built-in manager for a specific object type, such as images, meshes, or annotations.
- **Scene** – Serialized workspace containing all loaded objects and view states.
- **ROI (Region of Interest)** – User-defined subset of an image for focused analysis.
- **Puncta** – Point-based annotations (e.g., synapses).
- **SWC** – Skeleton file format for neuronal structures.
- **Full Resolution Rendering** – Streaming high-resolution image blocks to the GPU for detailed volume rendering.
- **High-precision paged interpolation** – Blend eight neighboring voxels in the shader to better distinguish
  peaks at different depths. Available for paged 3D images with full-resolution rendering enabled.
- **Tiled Rendering** – Splitting the renderable region into tiles to overcome GPU limits.

---

<!-- > 📸 **Screenshot to add:** Closing image showing a completed workspace with 2D and 3D windows side-by-side, annotated with key features referenced in this guide.-->
![Completed Atlas workspace with 2D and 3D views](images/workspace.png)
