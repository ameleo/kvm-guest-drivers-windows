# viogpu: VirtIO GPU display driver (Ameleo fork)

> **This is not the official virtio-win driver.** This branch of [Ameleo](https://www.ameleo.fr)'s fork
> carries changes that are not in
> [virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows), and its
> builds are not signed by Microsoft. For the official drivers, use the
> [virtio-win releases](https://github.com/virtio-win/kvm-guest-drivers-windows/releases) or the packages of
> your distribution.

A Windows display-only driver for QEMU's `virtio-vga` and `virtio-gpu-pci` devices, meant for remote desktops:
several monitors, any size the client asks for, and pictures shown without a copy.

## Where the code comes from

This branch, `viogpu-2d`, has three layers:

1. virtio-win's `master`.
2. Mikhail Malyshev's series ([@rucoder](https://github.com/rucoder)), under review upstream in
   [#1735](https://github.com/virtio-win/kvm-guest-drivers-windows/pull/1735). It restructures the driver and
   brings the monitors, their hot-plug, the EDID, the hardware cursor and the VSync. Most of what makes this
   driver work is his. The branch `viogpu-rucoder` holds his series alone.
3. Ameleo's changes on top, one commit each.

The series may still change before it is merged. This branch is then rebuilt on the new version, so its
history can be rewritten. The branch `viogpu-main` holds Ameleo's previous driver, which no longer evolves.

## Features

| Feature | What it does | Added by |
|---|---|---|
| **Several monitors** | Up to 16, each with its own size, EDID and pointer. They come and go with the host's displays. | #1735 |
| **Any size** | Each display takes the size the host asks for, with the help of `viogpuap`. | #1735 |
| **Pictures without a copy** | With blob resources, the host shows the frame buffer from the guest's memory. An idle desktop sends nothing. When the host refuses a frame buffer, that one is copied as before instead of staying black. | Ameleo |
| **Host refresh rate** | The modes and the VSync run at the rate in the EDID of the first display, from 24 to 240 Hz, and at 60 Hz without one. | Ameleo, on #1735's VSync |
| **Monitor placement** | Each display is placed where the host's layout has it. A place the user chooses afterwards stays until the host's layout changes. | Ameleo |
| **Hardware cursor** | In color, and for monochrome and masked-color shapes such as the text I-beam. | #1735, other shapes by Ameleo |
| **Diagnostics** | What the host offers is written in the registry, and a build option sends a trace to the serial port. | Ameleo |

## viogpu3d: the driver with 3D, in development

> **`viogpu3d` does not work on its own.** Windows draws the desktop with Direct3D, and looks for a user-mode
> driver that goes with the kernel one. None comes with this repository. Without one there is no desktop, only
> what little Windows draws itself. **For a display, use `viogpudo`**, which needs nothing else.

`viogpu3d` is built from the files of `viogpudo`, and adds what a full driver has: memory on the host, contexts,
and commands that the host's GPU runs. It passes the commands on without reading them, so that it is not tied to
a protocol of the host. Ameleo uses vDRM, where the guest runs the real driver of the GPU from Mesa.

It owes much to two drivers that came before it: the `viogpu3d` of Max R ([@max8rr8](https://github.com/max8rr8)),
in [#943](https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943), and the one of osy in
[utmapp/viogpu-wddm](https://github.com/utmapp/viogpu-wddm), which builds on it. The language between the kernel
driver and the user-mode ones is theirs. They are co-authors of the commits that follow their work.

To install it with user-mode drivers, complete `viogpu3d.inf` before you make the catalog:

- copy their files with the driver, in the driver store (`%13%`);
- name the Direct3D ones in `UserModeDriverName`, for Direct3D 9, 10, 11 and 12 in this order, `"<>"` for none;
- name the manifest of the Vulkan one in `VulkanDriverName`.

What they need to know about the kernel driver is in `shared/viogpum.h`. They have to check
`VIOGPU_ADAPTERINFO.Flags.Contract`, the version of that file's contract, and refuse one that they do not know.

The host needs a `-gl` device with `blob=on` and a shared memory window, such as `hostmem=4G`, and a virglrenderer
with the protocol, which QEMU turns on with `drm_native_context=on` for vDRM. To keep the 3D programs through a
sleep, put the device on a PCI Express port and add `x-pcie-pm-no-soft-reset=on`. Windows puts what the programs look
at in the shared memory window: when it is too small, they become slow.

## Host settings

```
-object memory-backend-memfd,id=mem,size=8G,share=on -machine memory-backend=mem
-device virtio-vga,blob=on,max_outputs=2
```

- **`max_outputs`** is the number of monitors the guest can have.
- **`blob=on`** with a shared `memfd` backend shows the pictures without a copy. Without either one the driver
  copies them.
- **Large modes** need higher limits in the host's `udmabuf` module: `size_limit_mb` is 64 by default, and an
  8K frame buffer takes about 127 MiB.
- **`-accel kvm,honor-guest-pat=on`** keeps the frame buffer write-combined on the host too, which spares its
  processor cache flushes. The driver works without it.
- **`-gl` devices** always take the copy path, because QEMU then only shows blob resources made by virglrenderer.

## Install

The INF installs the driver only. `viogpuap.exe`, which applies the sizes and the places, and `vgpusrv.exe`, the
service that starts it, are copied by hand:

1. Install the driver with `pnputil /add-driver viogpudo.inf /install`.
2. Put `viogpuap.exe` and `vgpusrv.exe` in the same folder, and run `vgpusrv.exe -i` as administrator.
3. Restart Windows.

Keep the two programs from the same build as the driver. The ones built from `viogpu-main` do not speak the same
language, so replace them when you move from one branch to the other, in either direction.

## Check which path is used

The driver writes these values under its key,
`HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\<number>`:

| Value | Meaning |
|---|---|
| `HostFeatureResourceBlob` | 1 when the host offers blob resources |
| `HostFeatureVirgl` | 1 on a `-gl` device |
| `UsesResourceBlob` | 1 when the driver uses blob resources. A single frame buffer may still be refused and copied |
| `HostNumScanouts` | The number of monitors the host allows |

## Known limits

- Windows cannot duplicate a display: the driver only extends the desktop.
- All the displays run at the refresh rate of the first one.
- The two blob resources of a display share the same memory, so a fast picture can tear.
- The pointer cannot invert the picture behind it. Pixels that ask for it are drawn black, or in their own color.
- Windows computes its scaling from the size in the host's EDID, which follows the window of the client. The
  scaling may change with it.

## Build

Use the EWDK. The version is given at build time and never committed:

```
msbuild viogpu\viogpu.sln -t:Rebuild -p:Configuration="Win11 Release" -p:Platform=x64 -p:SpectreMitigation=false ^
  -p:_RHEL_RELEASE_VERSION_=200 -p:_BUILD_MAJOR_VERSION_=<build> -p:_BUILD_MINOR_VERSION_=0
```

This gives `100.200.<build>.0`. Pass all three properties, and raise the number for each build you install.

For a trace on COM1, run `set CL=/DVIOGPU_SERIAL_TRACE=4` before `msbuild`, and start QEMU with
`-serial file:viogpu.log`. The number is the level, from 1 to 5. The driver then takes COM1 for itself, so keep
such a build in a test machine.

## Signature

The builds are test-signed. Windows loads them with test signing on, or with a policy that trusts the certificate.
A build that loads on any Windows needs an EV certificate and Microsoft's signature, which this fork does not have.
