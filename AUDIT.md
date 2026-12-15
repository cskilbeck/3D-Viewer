# Code Audit & Bug Tracker

Tracking document for bugs, edge cases, and build/CI issues identified in `3D-Viewer`.

---

## High Severity

- [x] **H1. GPU debug/validation layers enabled unconditionally in Release builds**
  - **Location:** `src/gpu_device.cpp:54`
  - **Issue:** `SDL_CreateGPUDevice(formats, true, preferred_driver)` passes `debug_mode = true` in all builds, hurting Release performance and risking validation failures on user machines.
  - **Fix:** Gate `debug_mode` on `#ifdef _DEBUG`.

- [x] **H2. Stuck drag state and permanently hidden/trapped cursor**
  - **Location:** `src/gpu_window.cpp:372-397`, `src/viewer.cpp:107-150`
  - **Issue:** `gpu_window::update()` drops `SDL_EVENT_MOUSE_BUTTON_UP` and `SDL_EVENT_MOUSE_MOTION` whenever `ImGui::GetIO().WantCaptureMouse` is true. Starting an orbit/pan/zoom drag in the viewport and releasing over an ImGui window (or losing window focus via Alt+Tab) leaves `dragging` stuck—and for MMB zoom, leaves the cursor hidden in relative mouse mode. Also releasing any button cancels an active drag regardless of which button started it.
  - **Fix:** Always forward mouse button release (and relative mouse motion while dragging/hidden) even if `WantCaptureMouse` is true, track which mouse button started the drag, and cancel active drags + restore cursor on `on_window_focus(0)`.

- [x] **H3. Uncaught exceptions on background loader thread call `std::terminate()`**
  - **Location:** `src/viewer.cpp:754-778`, `src/assimp_loader.cpp:308-341`, `src/model_builder.cpp:374-377`, `src/step_model.cpp:585-588`
  - **Issue:** `load_step_model()` runs on a `std::jthread` with no `try`/`catch`. OpenCascade throws `Standard_Failure` / `Standard_ConstructionError` on malformed geometry/normals:
    - `assimp_loader.cpp:337` checks `n.SquareLength() > 1e-30f`, but `gp_Dir` throws if length `<= gp::Resolution()` (`1e-12`, squared `1e-24`).
    - `model_builder.cpp:374` checks `sum.Modulus() <= 0`, but `gp_Dir` throws if `<= 1e-12`.
    - `assimp_loader.cpp:308-310` inverts `normal_transform` without checking for singular/zero determinant (`NaN`/`Inf`).
    - `step_model.cpp:585-588` sets `params.Deflection = diagonal * 0.001`, which is `0` for degenerate zero-extent shapes.
  - **Fix:** Guard `gp_Dir` with `gp::Resolution()` and finiteness checks, guard singular `normal_transform` and zero deflection, and catch `Standard_Failure` / `std::exception` / `...` in the loader thread and loaders so errors are reported cleanly via `load_error`.

- [x] **H4. Cross-thread data race on OpenCascade global `XCAFApp_Application` (and unnecessary memory retention)**
  - **Location:** `src/step_model.cpp:69-74, 516`, `src/viewer.cpp:849, 1349`
  - **Issue:** `load_occt_model()` calls `XCAFApp_Application::GetApplication()->NewDocument()` on the worker thread while `~step_document()` calls `Close(doc)` on the main thread when replacing or closing a model. `step_model::document` is never used after `load_occt_model()` returns, keeping the entire OCCT B-Rep/XCAF document in RAM unnecessarily.
  - **Fix:** Close and release the OCCT `TDocStd_Document` locally before `load_occt_model()` returns (using RAII on the loader thread), removing `step_model::document` and `step_document`.

- [x] **H5. Data race on `viewer::load_error`**
  - **Location:** `src/viewer.cpp:746, 768, 1566-1570`
  - **Issue:** The loader thread writes `load_error` under `loaded_mutex`, while `viewer::ui()` reads and clears `load_error` without locking. Starting another load while the `"Load failed"` popup is open races on `load_error`.
  - **Fix:** Keep a main-thread-only `display_load_error` string populated in `check_loaded()` under `loaded_mutex` and read/cleared exclusively on the main thread in `ui()`.

- [x] **H6. Crash and settings loss when initialization fails**
  - **Location:** `src/gpu_window.cpp:184-222`, `src/viewer.cpp:608-626, 697-726`, `src/gpu_device.cpp:68-71`
  - **Issue:** `gpu_window::init()` does not check `SDL_Init()` or `SDL_CreateWindow()`. If `viewer::on_init()` fails before ImGui backends are initialized, `gpu_window::update()` calls `on_closed()` -> `ImGui_ImplSDLGPU3_Shutdown()` / `ImGui_ImplSDL3_Shutdown()` on uninitialized backends. If `on_init()` fails before `load_settings()`, `viewer::on_closed()` calls `save_settings()`, overwriting the user's config with defaults. If `SDL_ClaimWindowForGPUDevice()` fails, `gpu` is leaked.
  - **Fix:** Check `SDL_Init`/`SDL_CreateWindow`, destroy `gpu` on failed claim, track `imgui_backends_initialized` and `settings_loaded` flags, and guard shutdown/save accordingly.

- [x] **H7. Unhandled exceptions on malformed settings JSON or config directory errors (plus static init order)**
  - **Location:** `src/settings.h:105-116`, `src/util.cpp:99`, `src/gpu_window.cpp:26`
  - **Issue:** `settings_t::from_json()` calls `j.at(#name).get<type>()` with no exception handling; a corrupted/mistyped field crashes on startup. `config_path()` calls throwing `create_directories(base_path)` and is invoked during static initialization in `gpu_window.cpp:26` (depending on `extern app_name` and running even in `--check` mode).
  - **Fix:** Catch per-field JSON conversion errors in `from_json()` and fall back to defaults with a warning; use `std::error_code` in `config_path()`; compute `imgui_ini_filename` inside `gpu_window::init()` instead of at static initialization time.

- [x] **H8. Null pipeline dereference, MSAA target mismatch, and unchecked transfer-buffer/command-buffer pointers**
  - **Location:** `src/model_renderer.cpp:229-240, 795-809, 964, 1235-1259`, `src/gpu_device.cpp:130-140, 189-194`
  - **Issue:** `set_samples()` ignores `create_pipelines()` failure (leaving pipelines `nullptr` for `render()`). If `msaa_texture` creation fails while `sample_count > 1`, `render()` binds the 1x swapchain color target alongside MSAA `depth_texture` and MSAA pipelines. `SDL_MapGPUTransferBuffer()` and `SDL_AcquireGPUCommandBuffer()` are unchecked before `memcpy`/use.
  - **Fix:** Fall back to `SDL_GPU_SAMPLECOUNT_1` (or disable drawing safely) if pipeline/MSAA target creation fails; check `mapped` and `cmd` for `nullptr` in `gpu_device.cpp` and `model_renderer.cpp`; guard `render()` when required pipelines/targets are null.

---

## Medium Severity

- [x] **M1. Inverted normals on mirrored Assimp meshes without file normals**
  - **Location:** `src/assimp_loader.cpp:332-364`, `src/model_builder.cpp:336-389`
  - **Issue:** `assimp_loader` bakes mirrored transforms into vertex positions before calling `add_triangles(..., reversed=false, flip_winding=mirrored)`. When `!HasNormals()`, `add_creased_triangles()` computes `(p1 - p0) x (p2 - p0)` on mirrored positions before swapping winding, leaving normals inverted.

- [x] **M2. Depth peeling clips transparent surfaces and edges behind alpha-masked cutouts**
  - **Location:** `src/model_renderer.cpp:387-388, 1120-1133`, `src/shaders_hlsl/depth_only.frag.hlsl`
  - **Issue:** Alpha-masked (`MASK`) geometry is in the opaque range, but `opaque_depth_pipeline` uses `depth_only_frag` without alpha-testing, writing solid depth across cutout holes.

- [x] **M3. `.vrm` files omitted from glTF convention & unit handling**
  - **Location:** `src/assimp_loader.cpp:101, 521`
  - **Issue:** `.vrm` is listed under glTF in `readme.md`, but omitted from the meters list and `gltf` flag check in `assimp_loader.cpp`.

- [x] **M4. CAD faces without normals misuse parametric UV nodes as texture coordinates**
  - **Location:** `src/model_builder.cpp:198` vs `src/model_builder.cpp:322`
  - **Issue:** `add_creased_triangles()` ignores `mesh_only` when setting `has_uvs`.

- [x] **M5. Orthographic transparency sorting uses point distance instead of view-axis depth**
  - **Location:** `src/model_renderer.cpp:939-940, 1380`
  - **Issue:** Sorting by `|pos - eye|` in orthographic mode misorders geometry at viewport edges vs center; should sort by `dot(pos - eye, forward)`.

- [x] **M6. Orthographic `far_z` can clip geometry/grid when panned far along `+forward`**
  - **Location:** `src/camera.cpp:315-322, 337-342`
  - **Issue:** `far_z` is based on `eye().length()`, which shrinks when `target` is panned far along `+forward`, potentially clipping geometry near `target`.

- [x] **M7. Edge-only (wireframe) CAD parts are discarded by `end_part()`**
  - **Location:** `src/step_model.cpp:494`, `src/model_builder.cpp:79-81`
  - **Issue:** `end_part()` returns `-1` when `num_indices == 0 && !has_transparent`, ignoring `num_edge_vertices`. Edges become orphaned (unselectable, cannot be hidden/isolated).

- [x] **M8. Zero/negative viewport width causes division-by-zero projection & unclamped scissor**
  - **Location:** `src/viewer.cpp:475-478, 1686`, `src/camera.cpp:129-130`, `src/model_renderer.cpp:1085, 1266`
  - **Issue:** Aspect ratio checks only `viewport_height > 0`, not `viewport_width > 0`. Scissor rect truncates fractional DPI coords and doesn't clamp to target bounds.

- [x] **M9. Single-instance socket issues: spurious focus stealing, macOS `SIGPIPE`, detached thread**
  - **Location:** `src/single_instance.cpp:137-155, 172-191, 252-263`
  - **Issue:** Probing via `connect_to_running()` sends 0 bytes, waking the running instance; macOS lacks `SO_NOSIGPIPE`; failed `listen()` leaks socket file; `detach()` on failed wake can race with re-listening; `absolute()` can throw.

- [x] **M10. Non-ASCII Windows usernames break `config_path()`**
  - **Location:** `src/util.cpp:55-68`
  - **Issue:** Uses ANSI `std::getenv("LOCALAPPDATA")` / `"USERPROFILE"` instead of `_wgetenv`.

- [x] **M11. Non-monotonic `system_clock` used for timers, animations, zoom, and logging**
  - **Location:** `src/util.h:39-43`, `src/log.cpp:15, 70`
  - **Issue:** `get_time()` uses `system_clock` instead of `steady_clock`, breaking `update_zoom()`, `camera::update()`, and `is_idle()` on wall-clock adjustments.

- [x] **M12. `edge_pipeline` writes depth for alpha-blended AA fringes**
  - **Location:** `src/model_renderer.cpp:451-452`
  - **Issue:** `enable_depth_write = true` causes semi-transparent edge fringes to clip crossing edges and axes.

- [x] **M13. Quantization overflow & signed-overflow UB in `add_feature_edges()`**
  - **Location:** `src/model_builder.cpp:248-259`
  - **Issue:** `std::llround(p / cell)` doesn't subtract box center first (overflow far from origin), and hash multiplies signed `int64_t`.

- [x] **M14. `-ffast-math` / `/fp:fast` NaN hazards in Release builds**
  - **Location:** `cmake/compile_options.cmake:45, 53, 67`
  - **Issue:** Any `NaN` in geometry breaks `std::sort` strict weak ordering in `update_sorted()`.

---

## Low Severity & Build / CI

- [x] **L1. `LOG_FATAL` `SAFE_TRAP()` is unreachable dead code & `log_level_none` OOB**
  - **Location:** `src/log.h:132-138`, `src/log.cpp:33-54, 82-84`
  - **Issue:** `emit()` calls `exit(1)` before `log()` reaches `SAFE_TRAP()`. `log_level_colors`/`log_level_names` lack bounds checks for `log_level_none` (6).

- [x] **L2. Potential integer overflows in texture size calculations**
  - **Location:** `src/gpu_device.cpp:178`, `src/model_builder.cpp:41`
  - **Issue:** `uint32_t size = width * height * 4;` can overflow `uint32_t`; `stbi_load_from_memory` truncates `size_t` to `int`.

- [x] **L3. Minor UI, camera, picking, and loader edge cases**
  - `src/viewer.cpp:681`: `#ifdef WIN32` instead of `#ifdef _WIN32` (skipped on MinGW GCC); `gpu_window::set_icon()` / `assets/icon.png` unused.
  - `src/viewer.cpp:1166`: `std::log(nice_spacings[i] / settings.grid_spacing)` breaks if `grid_spacing <= 0`.
  - `src/viewer.cpp:1652-1653`: `gpu_render()` runs before `ui()`, lagging 1 frame behind dock layout changes.
  - `src/camera.cpp:72-73, 182`: `look_along()` zero `up` if parallel to `up_hint`; `std::log(anim_from_distance)` fails if `distance <= 0`.
  - `src/util.cpp:315`: `RightAlignButtons()` underflows `labels.size() - 1` when empty.
  - `src/step_model.cpp:156, 368-375, 721-757`: Unchecked `file.read()` in `load_texture()`; sub-shape style overwrite order; brute-force `pick()` without BVH.
  - `src/assimp_loader.cpp:289-295`: Emissive factor `[0,0,0]` override deviates from glTF 2.0 spec; `occlusion_texture` omitted from `has_pbr_materials`.
  - `src/model_check.cpp:28, 97`: `.extension().string()` can throw on Windows for non-ASCII extensions; `recursive_directory_iterator` throws on mid-traversal errors.

- [x] **L4. Build & CI issues**
  - `.github/workflows/releaser.yml:41-45`: Ubuntu CI apt list missing `libvulkan-dev` and several SDL3 deps listed in `readme.md`.
  - `.github/workflows/releaser.yml:66`: Windows CI uses Visual Studio multi-config generator, causing `cmake/occt.cmake` to build both Debug and Release OCCT for a Release-only workflow.
  - `cmake/compile_shaders.cmake:17`: Hardcodes `x86_64` DXC binary on Linux; `compile_msl_to_metallib` is dead code.
  - `src/CMakeLists.txt:135`: `NOT CMAKE_BUILD_TYPE STREQUAL "Debug"` breaks on multi-config macOS generators (Xcode).
