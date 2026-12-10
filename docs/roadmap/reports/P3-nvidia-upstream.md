# P3 M3.6-F: upstream draft for steelbrain/metal2vulkan

Status: draft only. Nothing has been posted. The owner decides whether to file it
and where (an issue on metal2vulkan, with a copy or a link on reims-vgpu).

The patch is `packaging/patches/metal2vulkan-pascal.patch`. It applies to
metal2vulkan `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699`, alone or on top of
`metal2vulkan-vk-incomplete.patch`.

---

**Title:** runtime: do not enable `VK_KHR_shader_quad_control` without `VK_KHR_shader_maximal_reconvergence` (NVIDIA Pascal refused)

**Body:**

On a GeForce GTX 1050 Ti (Pascal) with NVIDIA's Windows driver 560.94
(Vulkan 1.3.280), `Device::new` fails with:

```
Translation { error: InvalidDescriptor(DeviceDescription { detail: "enables KhrShaderQuadControl without KhrShaderMaximalReconvergence" }), functions: [] }
```

In reims-vgpu this shows as `MTLCreateSystemDefaultDevice: metal2vulkan-runtime
refused it (the translator refused it: InvalidDescriptor(DeviceDescription { detail: _ }))`,
followed by `rvg_graphics_device_create: the host refused ...`. The same machine's
Intel UHD 630 works.

**Cause.** The driver lists `VK_KHR_shader_quad_control` (and reports
`shaderQuadControl`), but it does not list `VK_KHR_shader_maximal_reconvergence`.
The registry says quad control requires maximal reconvergence. `floor::decide`
(`crates/metal2vulkan-runtime/src/floor.rs`) enables every listed extension in
`OPTIONAL_EXTENSIONS` and copies `QUAD_CONTROL` from the reported features. It
does not check for the required extension. `DeviceDescription::with_enabled`
(`crates/metal2vulkan/src/device/enables.rs:659-666`) then refuses the enable set,
which is correct. Creating the device with that set would also break
VUID-vkCreateDevice-ppEnabledExtensionNames-01387.

vulkaninfo on that device: `VK_KHR_shader_quad_control` revision 1 is listed and
`shaderQuadControl = true`. `VK_KHR_shader_maximal_reconvergence` and
`VK_KHR_shader_subgroup_uniform_control_flow` are not listed.

**Fix.** In `decide`, take quad control (both the extension and
`shaderQuadControl`) only where the device reports `shaderMaximalReconvergence`.
That feature is read only from a device that lists its extension. A device that
lists quad control without maximal reconvergence is then handled like a device
without quad control. Its fragment functions that need whole quads are refused with
`SubgroupOperations`, as the README states for that case. Everything else works.

Tests (`crates/metal2vulkan-runtime/src/tests/floor.rs`):
- new: `quad_control_without_maximal_reconvergence_is_not_enabled`. It fails without
  the fix at the extension assertion.
- `quad_control_is_enabled_where_reported` and `an_optional_extension_is_enabled_where_listed`
  now list maximal reconvergence beside quad control, as a valid device does.
- The README's Quad control section states the extra condition.

Verified on Windows 10 19045, i5-8400, GTX 1050 Ti (560.94) and UHD 630:
- `cargo test -p metal2vulkan-runtime --lib`: 207 passed, 1 failed, 2 ignored. The
  failure, `tests::stage::an_ended_breach_holds_to_its_helper_version_and_is_a_miss_below_it`,
  is not related to this change. It comes from a Windows checkout with
  `core.autocrlf=true`: `helper_code()` searches `stage.rs` for `"\n}\n"`, and the
  CRLF file does not contain it.
- A probe that calls `Instance::new`, `physical_devices` and `Device::new` on each GPU
  printed the refusal above for the GTX 1050 Ti before the change. After the change
  it opens both GPUs.

The build used Rust 1.100.1 stable with `RUSTC_BOOTSTRAP=1`, because of the
workspace's `-Z` flags, not the pinned nightly.

---

Not included in the draft: on 2026-12-07 QEMU with reims-vgpu was rebuilt with this patch
(`P3-nvidia-build.md`). `reims-graphics-pci` then opened on the GTX 1050 Ti in a throwaway run with
the guest paused. A macOS guest run on the GTX 1050 Ti is not verified yet. The owner has not
approved posting: do not post this draft.
