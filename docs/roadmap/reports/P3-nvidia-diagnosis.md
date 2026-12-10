# P3 M3.6-D: why metal2vulkan refuses the GTX 1050 Ti

Date: 2026-12-07. Tracks TD-52 and limitation L-01.

## Result

The NVIDIA driver 560.94 lists `VK_KHR_shader_quad_control` on the GTX 1050 Ti
(Pascal) but does not list `VK_KHR_shader_maximal_reconvergence`. The Vulkan
registry says quad control requires maximal reconvergence. metal2vulkan-runtime
enables quad control whenever the device lists it. The translator then checks the
enabled extensions against their requirements and refuses the description with:

```
InvalidDescriptor(DeviceDescription { detail: "enables KhrShaderQuadControl without KhrShaderMaximalReconvergence" })
```

reims-vgpu prints this with the detail hidden (`detail: _`). QEMU then reports
`rvg_graphics_device_create: the host refused memory, a pipe, a thread or a GPU device`.

No missing feature, limit or floor requirement causes the refusal. The GPU passes
metal2vulkan's floor check (`PhysicalDevice::check`). Without that check,
`Device::new` would have returned `BelowFloor`, not `Translation`. The only cause is
the extension pair. The Intel UHD 630 lists neither extension, so it is not affected.

## Code path

Source: steelbrain/metal2vulkan at `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699`.
reims-vgpu `3731afd9b13416a24f74ec27a90b3913aef2dcc0` uses this revision through
`Cargo.toml` lines 36 and 40.

1. `crates/metal2vulkan-runtime/src/floor.rs:69`: `VK_KHR_shader_quad_control` is in
   `OPTIONAL_EXTENSIONS`.
2. `floor.rs:1358` `decide()`: line 1432 copies `QUAD_CONTROL` (`shaderQuadControl`, line 755)
   from the reported features. Lines 1495-1501 add every listed optional extension to
   `Capabilities::extensions`. Neither step checks for `VK_KHR_shader_maximal_reconvergence`.
3. `floor.rs:869` `shader_enables()` passes both items to the translator as an `EnableSet`.
4. `crates/metal2vulkan-runtime/src/device.rs:1477` (`description()`, called from
   `Device::new` at line 565): `DeviceDescription::query(...).with_enabled(&floor::shader_enables(..))`.
5. `crates/metal2vulkan/src/device/enables.rs:638` `with_enabled()`: lines 659-666 check each
   enabled extension's requirements. Line 358 records
   `KhrShaderQuadControl => fact(true, None, &[(KhrShaderMaximalReconvergence, None)])`.
   Line 665 returns `invalid("enables {e:?} without {d:?}")`, which line 601 builds as
   `Error::InvalidDescriptor(DescriptorError::DeviceDescription { detail })`.

### Every check that can return `InvalidDescriptor(DeviceDescription)`

| Place (metal2vulkan `0b0ac58e`) | Condition | GTX 1050 Ti |
|---|---|---|
| `ash_interop/query.rs:992-998` | `vkEnumerateDeviceExtensionProperties` fails | passes |
| `ash_interop/query.rs:1170-1180` | `vkGetPhysicalDeviceImageFormatProperties2` fails for a color attachment, with any error except `ERROR_FORMAT_NOT_SUPPORTED` | passes |
| `device/enables.rs:640-644` | a feature is enabled that the description does not list | passes |
| `device/enables.rs:645-648` | an extension is enabled that the description does not list | passes |
| `device/enables.rs:650-656` | a feature is enabled, but neither its core version nor any of its extensions is enabled | passes |
| `device/enables.rs:659-666` | an enabled extension's required extension is not enabled | **fails: `KhrShaderQuadControl` without `KhrShaderMaximalReconvergence`** |
| `device/enables.rs:668-672` | the device lists `VK_KHR_portability_subset`, but it is not enabled | passes (not listed) |
| `device/enables.rs:674-676` | a multiview co-enable rule is broken | passes |
| `device/enables.rs:788-810` `check_invariants` | a listed feature is not exposed; a `FEATURE_NEEDS` pair is incomplete; `ShaderQuadControl` is listed without `ShaderMaximalReconvergence` | not reached. Run without the fix, it would fail on the last condition |
| `device/derive.rs:150-158` | the identity pointer and handle domains are not set together | passes (default policy) |
| `device/khronos.rs:47` | a malformed Khronos profile JSON | not used at run time |

## Data

`vulkaninfo` came from `C:\Windows\System32\vulkaninfo.exe` (loader 1.3.x). The
commands were `vulkaninfo --json=0` (NVIDIA) and `--json=1` (Intel). The JSON files
are kept outside the repository, in `H:\Coding\gpu-src\vkinfo\`:

- `nvidia.json`, SHA-256 `7642bccdb055e16d3e189e9b93919005459d2009e039aba99db9a57f219e55df`.
- `intel.json`, SHA-256 `5e43fd243409f2dbd2ee86cbd130775eda3be53c1f438dbe018fc6708ee6dbb9`.

| | GTX 1050 Ti | UHD 630 |
|---|---|---|
| apiVersion | 1.3.280 | 1.3.215 |
| driver | NVIDIA 560.94 (`DRIVER_ID_NVIDIA_PROPRIETARY`) | Intel 101.2140 |
| device extensions | 188 | 109 |
| `VK_KHR_shader_quad_control` | **listed** (spec version 1); `shaderQuadControl = true` | not listed |
| `VK_KHR_shader_maximal_reconvergence` | **not listed** | not listed |
| `VK_KHR_shader_subgroup_uniform_control_flow` | not listed | listed |

The other differences between the two GPUs do not affect this refusal. They are
features that one GPU has and the other lacks, such as `shaderFloat16` (Intel only),
`shaderBufferInt64Atomics` (NVIDIA only), the extended dynamic state 3 features and
the descriptor buffer features (NVIDIA only). metal2vulkan treats each of them as
optional or as above the floor.

### Run-time confirmation

A small probe was built with Rust 1.100.1 stable. It calls `metal2vulkan-runtime`
`0b0ac58e` through `Instance::new`, `physical_devices` and `Device::new`
(`H:\Coding\gpu-src\probe`). It printed the error with its detail:

```
GPU0: Translation { error: InvalidDescriptor(DeviceDescription { detail: "enables KhrShaderQuadControl without KhrShaderMaximalReconvergence" }), functions: [] }
GPU1: opened
```

GPU0 is the GTX 1050 Ti and GPU1 is the UHD 630.

## Who is wrong

The driver does not follow the registry dependency for `VK_KHR_shader_quad_control`.
Enabling quad control without maximal reconvergence would also break
VUID-vkCreateDevice-ppEnabledExtensionNames-01387. metal2vulkan's translator is right
to refuse that enable set. The runtime is too trusting: it should not offer an
extension without the extension it requires. The fix belongs in the runtime's floor.
The GPU is then treated like the Intel GPU, which has no quad control:
fragment functions that need whole quads for their group operations are refused
(`SubgroupOperations`), and everything else works. See
`P3-nvidia-upstream.md` and `packaging/patches/metal2vulkan-pascal.patch`.
