/*
 * Copyright (C) 2019-2022 Red Hat, Inc.
 * Copyright (C) 2026 Zededa, Inc.
 *
 * Written By: Vadim Rozenfeld <vrozenfe@redhat.com>
 *             Mikhail Malyshev <mike.malyshev@gmail.com>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met :
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and / or other materials provided with the distribution.
 * 3. Neither the names of the copyright holders nor the names of their contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#pragma once

#include "viogpu.h"
#include "viogpu_queue.h"
#include "viogpu_commands.h"
#include "viogpu_resources.h"
#include "viogpu_display.h"
#include "viogpu_cursor.h"
#include "viogpu_vsync.h"
#include "viogpu_helper.h"
#include "viogpu_hostdisplays.h"
#if defined(VIOGPU3D)
#include "viogpu_engine.h"
#include "viogpu_hwqueue.h"
#include "viogpu_host3d.h"
#include "viogpu_screen.h"
#endif

#pragma pack(push)
#pragma pack(1)

typedef struct
{
    UINT DriverStarted : 1;
    UINT PointerEnabled : 1;
    UINT VgaDevice : 1;
    UINT FlexResolution : 1;
    UINT UsePhysicalMemory : 1;
    UINT UsePresentProgress : 1;
    UINT Unused : 26;
} DRIVER_STATUS_FLAG;

#pragma pack(pop)

// The bugcheck screen: the firmware's frame buffer in BAR 0, as dxgkrnl knows it, mapped once at start.
// SystemDisplayEnable shows it, and SystemDisplayWrite draws into it.
typedef struct _VIOGPU_SYSTEM_DISPLAY
{
    DXGK_DISPLAY_INFORMATION DispInfo;
    PVOID FrameBuffer;
    BOOLEAN Enabled;
} VIOGPU_SYSTEM_DISPLAY;

class VioGpuDod;

// The virtio-gpu format of a D3DDDIFORMAT.
UINT ColorFormat(UINT format);

// The most components an adapter has.
#define VIOGPU_MAX_COMPONENTS 12

class VioGpuAdapter : IVioGpuPCI
{
  public:
    VioGpuAdapter(_In_ VioGpuDod *pVioGpuDod);
    ~VioGpuAdapter(void);
    void Shutdown(void);
    VioGpuDisplayController *GetController(void)
    {
        return &m_Controller;
    }
    VioGpuResources *GetResources(void)
    {
        return &m_Resources;
    }
    VioGpuCursor *GetCursor(void)
    {
        return &m_Cursor;
    }
#if defined(VIOGPU3D)
    // The engine of the programs, the one that moves the memory, and the one with this number (VIOGPU_NODE_3D).
    VioGpuEngine *GetEngine(void)
    {
        return &m_Engine;
    }
    VioGpuEngine *GetPagingEngine(void)
    {
        return &m_PagingEngine;
    }
    VioGpuEngine *GetEngine(UINT Node)
    {
        return Node == VIOGPU_NODE_PAGING ? &m_PagingEngine : &m_Engine;
    }
    // NULL for an engine without hardware queues. They are all on, or none is.
    VioGpuHwQueues *GetHwQueues(UINT Node = VIOGPU_HW_QUEUE_NODE)
    {
        UINT Index = Node - VIOGPU_HW_QUEUE_NODE;
        return Node >= VIOGPU_HW_QUEUE_NODE && Index < VIOGPU_HW_ENGINES ? &m_HwQueues[Index] : NULL;
    }
    VioGpuHost3D *GetHost3D(void)
    {
        return &m_Host3D;
    }
    VioGpuScreen *GetScreen(void)
    {
        return &m_Screen;
    }
    UINT GetNumCapsets(void) const
    {
        return m_u32NumCapsets;
    }
#endif
    VioGpuVSync *GetVSync(void)
    {
        return &m_VSync;
    }
    VioGpuHelperChannel *GetHelperChannel(void)
    {
        return &m_HelperChannel;
    }
    VioGpuCommands *GetCommands(void)
    {
        return &m_Commands;
    }
    UINT32 GetNumScanouts(void)
    {
        return m_u32NumScanouts;
    }
    // The device's max_cursor_size, 0 unless VIRTIO_GPU_F_CURSOR_SIZE was negotiated, which the registry decides
    // (VioGpuDod::GetMaxCursorSizeSetting).
    UINT32 GetMaxCursorSize(void)
    {
        return m_u32MaxCursorSize;
    }
    BOOLEAN HasFeature(UINT Feature)
    {
        return virtio_is_feature_enabled(m_u64GuestFeatures, Feature);
    }
    // Frame buffers are shown from the guest's pages, as blob resources. Not with virgl: QEMU's device then only shows
    // blob resources that virglrenderer made, and refuses these.
    BOOLEAN ShowsGuestPages()
    {
        return HasFeature(VIRTIO_GPU_F_RESOURCE_BLOB) && !HasFeature(VIRTIO_GPU_F_VIRGL);
    }
    // Whether the device offers a feature, negotiated or not.
    BOOLEAN HostOffers(UINT Feature)
    {
        return virtio_is_feature_enabled(m_u64HostFeatures, Feature);
    }
    UINT32 ReadConfigEvents(void);
    void ClearConfigEvents(UINT32 Events);
    BOOLEAN ModeFits(ULONG Width, ULONG Height);
    NTSTATUS SetPowerState(DXGK_DEVICE_INFO *pDeviceInfo, DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType);
    NTSTATUS HWInit(PCM_RESOURCE_LIST pResList, DXGK_DISPLAY_INFORMATION *pDispInfo);
    BOOLEAN InterruptRoutine(_In_ PDXGKRNL_INTERFACE pDxgkInterface, _In_ ULONG MessageNumber);
    VOID DpcRoutine(_In_ PDXGKRNL_INTERFACE pDxgkInterface);
    VOID ResetDevice(VOID);
    CPciResources *GetPciResources(void)
    {
        return &m_PciResources;
    }
    BOOLEAN ResetToVgaMode(void);
    BOOLEAN IsMSIEnabled()
    {
        return m_PciResources.IsMSIEnabled();
    }
    // The interrupt messages whose lock fences the ISR: every MSI message Windows granted, or the line.
    ULONG GetMessageCount()
    {
        return IsMSIEnabled() ? m_PciResources.GetMessageCount() : 1;
    }
    // The message whose ISR notifies dxgkrnl, DXGK_DRIVERCAPS.InterruptMessageNumber: the control queue's with one
    // message per cause, else message 0, which also stands for the line. The VSync notifies under its interrupt lock
    // too.
    ULONG GetNotifyMessage()
    {
        return m_PciResources.IsMessagePerCause() ? VIRTIO_GPU_MSIX_CTRL_VECTOR : 0;
    }
    // Under the interrupt lock: the ISR handles interrupts. They are on from before the device opens until after it is
    // reset, so while they are off the device is closed.
    BOOLEAN AreInterruptsOn(void) const
    {
        return m_InterruptsOn;
    }
    // A source was presented to: the next control-queue interrupt reports it complete (UsePresentProgress).
    void PresentPending(UINT SourceId)
    {
        InterlockedOr(&m_PresentPending, (LONG)(1UL << SourceId));
    }
    PHYSICAL_ADDRESS GetFrameBufferPA(void)
    {
        return m_PciResources.GetPciBar(0)->GetPA();
    }
    PDXGKRNL_INTERFACE GetDxgkInterface(void);

    VioGpuDod *GetVioGpu(void)
    {
        return m_pVioGpuDod;
    }
    ULONG GetInstanceId(void)
    {
        return m_Id;
    }

  protected:
  private:
    NTSTATUS VioGpuAdapterInit(void);
    void VioGpuAdapterClose(void);
    void InitDisplay(DXGK_DISPLAY_INFORMATION *pDispInfo);
    BOOLEAN AckFeature(UINT64 Feature);
    NTSTATUS VirtIoDeviceInit(void);
    NTSTATUS StartComponents(void);
    void OpenComponents(void);
    void CloseComponents(void);
    void StopComponents(void);
#if defined(VIOGPU3D)
    // A sleep that the device goes through without a reset, when it can (VioGpuHost3D::KeepsStateInD3): what the host
    // has for the programs stays. FALSE when the device has to be closed, or opened, as usual.
    BOOLEAN FallAsleep(void);
    BOOLEAN WakeUp(void);
#endif

  private:
    VioGpuDod *m_pVioGpuDod;
    VioGpuDisplayController m_Controller;
    ULONG m_Id;

    VirtIODevice m_VioDev;
    CPciResources m_PciResources;
    UINT64 m_u64HostFeatures;
    UINT64 m_u64GuestFeatures;
    UINT32 m_u32NumCapsets;
    UINT32 m_u32NumScanouts;
    UINT32 m_u32MaxCursorSize;
    VioGpuQueue m_CtrlQueue;
    VioGpuQueue m_CursorQueue;
    VioGpuCommands m_Commands;
    VioGpuBuf m_GpuBuf;
    VioGpuResources m_Resources;
    volatile ULONG m_PendingWorks;
    // The sources presented to since the last control-queue interrupt, a bit each, when UsePresentProgress is set: the
    // ISR reports their presents complete.
    volatile LONG m_PresentPending;
    // The ISR and the DPC use the device and the queues only while this is set. It changes only in
    // SwitchInterrupts, under the interrupt lock of each message whenever one can be taken, so an ISR never touches a
    // device that is not open yet or whose rings are gone. The DPC reads it without the lock: VioGpuAdapterClose
    // switches it off before flushing the DPCs, so a DPC that read it set finishes before the rings are deleted.
    volatile BOOLEAN m_InterruptsOn;
    // The causes still pending when interrupts were last switched on, which belonged to the open before: logged by
    // SwitchInterrupts.
    ULONG m_DroppedWorks;
    // The device is open between VioGpuAdapterInit and VioGpuAdapterClose, which run in level 3 DDIs,
    // DxgkDdiStopDeviceAndReleasePostDisplayOwnership or the bugcheck flow.
    BOOLEAN m_bDeviceOpen;
    // Between FallAsleep and WakeUp: the device is open, but it may not answer, not even for its registers.
    BOOLEAN m_bAsleep;
    void SwitchInterrupts(BOOLEAN On);
    static BOOLEAN InterruptsOnCb(PVOID Context);
    static BOOLEAN InterruptsOffCb(PVOID Context);
    VioGpuCursor m_Cursor;
    VioGpuVSync m_VSync;
#if defined(VIOGPU3D)
    VioGpuEngine m_Engine;
    VioGpuEngine m_PagingEngine;
    VioGpuHwQueues m_HwQueues[VIOGPU_HW_ENGINES];
    VioGpuHost3D m_Host3D;
    VioGpuScreen m_Screen;
#endif
    VioGpuHelperChannel m_HelperChannel;
    VioGpuHostDisplays m_HostDisplays;
    // The components, in the order they open (VioGpuComponent): how many there are, how many of them started, and
    // whether they are open.
    VioGpuComponent *m_Components[VIOGPU_MAX_COMPONENTS];
    UINT m_ComponentCount;
    UINT m_ComponentsStarted;
    BOOLEAN m_bComponentsOpen;
};

class VioGpuDod
{
  private:
    DEVICE_OBJECT *m_pPhysicalDevice;
    DXGKRNL_INTERFACE m_DxgkInterface;
    DXGK_DEVICE_INFO m_DeviceInfo;

    DEVICE_POWER_STATE m_MonitorPowerState;
    DEVICE_POWER_STATE m_AdapterPowerState;
    DRIVER_STATUS_FLAG m_Flags;
    UINT m_MaxCursorSizeSetting;

    VIOGPU_SYSTEM_DISPLAY m_SystemDisplay;

    DXGK_DISPLAY_INFORMATION m_SystemDisplayInfo;

    DXGKARG_SETPOINTERSHAPE m_PointerShape;
    // The adapter, from the StartDevice that makes it (the ISR and the DPC reach it while it starts) until StopDevice
    // or a failed StartDevice frees it; NULL otherwise. The DDIs driver.cpp gates on IsDriverActive use it only while
    // DriverStarted is set; QueryAdapterInfo, the ISR, the DPC, ResetDevice and SystemDisplayEnable, which dxgkrnl may
    // call on a stopped device, check it.
    VioGpuAdapter *m_pHWDevice;

    USHORT m_PersistentDispMode0Width;
    USHORT m_PersistentDispMode0Height;
#if defined(VIOGPU3D)
    LUID m_AdapterLuid;
    BOOLEAN m_WantsHwQueues;
    ULONGLONG m_VideoMemorySize;
#endif

  public:
    VioGpuDod(_In_ DEVICE_OBJECT *pPhysicalDeviceObject);
    ~VioGpuDod(void);
#pragma code_seg(push)
#pragma code_seg()
    BOOLEAN IsDriverActive() const
    {
        return m_Flags.DriverStarted;
    }
#if defined(VIOGPU3D)
    // NULL unless the driver is active.
    VioGpuAdapter *GetAdapter(void) const
    {
        return m_Flags.DriverStarted ? m_pHWDevice : NULL;
    }
    // What Windows named the adapter when it started the device.
    LUID GetAdapterLuid(void) const
    {
        return m_AdapterLuid;
    }
    // Unless HwQueues is 0 in the registry key of the adapter.
    BOOLEAN WantsHwQueues(void) const
    {
        return m_WantsHwQueues;
    }
    // How much memory the graphics card is to show, 0 when nobody has told. It is in MB in the registry key of the
    // adapter: VideoMemorySize, which the user may set, as several machines may share a card, or else CardMemorySize,
    // what a user-mode driver said since an earlier start (KeepCardSize). It stays the same until the next start.
    ULONGLONG GetVideoMemorySize(void) const
    {
        return m_VideoMemorySize;
    }
    void KeepCardSize(ULONGLONG Size);
#endif
    BOOLEAN IsPointerEnabled() const
    {
        return m_Flags.PointerEnabled;
    }
    void SetPointerEnabled(BOOLEAN Enabled)
    {
        m_Flags.PointerEnabled = Enabled;
    }
    // MaxCursorSize from the registry: the largest cursor the driver may ask the device for. Above POINTER_SIZE, the
    // driver negotiates VIRTIO_GPU_F_CURSOR_SIZE; at or below it, it never does.
    UINT GetMaxCursorSizeSetting() const
    {
        return m_MaxCursorSizeSetting;
    }
    BOOLEAN IsVgaDevice(void) const
    {
        return m_Flags.VgaDevice;
    }
    void SetVgaDevice(BOOLEAN Vga)
    {
        m_Flags.VgaDevice = Vga;
    }
    BOOLEAN IsFlexResolution(void) const
    {
        return m_Flags.FlexResolution;
    }
    void SetFlexResolution(BOOLEAN FlexRes)
    {
        m_Flags.FlexResolution = FlexRes;
    }
    BOOLEAN IsUsePhysicalMemory() const
    {
        return m_Flags.UsePhysicalMemory;
    }
    void SetUsePhysicalMemory(BOOLEAN enable)
    {
        m_Flags.UsePhysicalMemory = enable;
    }
    BOOLEAN IsUsePresentProgress() const
    {
        return m_Flags.UsePresentProgress;
    }
    void SetUsePresentProgress(BOOLEAN enable)
    {
        m_Flags.UsePresentProgress = enable;
    }
    void SetPersistentDispMode0Width(USHORT res)
    {
        m_PersistentDispMode0Width = res;
    }
    USHORT GetPersistentDispMode0Width()
    {
        return m_PersistentDispMode0Width;
    }
    void SetPersistentDispMode0Height(USHORT res)
    {
        m_PersistentDispMode0Height = res;
    }
    USHORT GetPersistentDispMode0Height()
    {
        return m_PersistentDispMode0Height;
    }
    BOOLEAN IsPersistentDispMode0Set()
    {
        return (m_PersistentDispMode0Width > 0) && (m_PersistentDispMode0Height > 0);
    }
#pragma code_seg(pop)

    NTSTATUS StartDevice(_In_ DXGK_START_INFO *pDxgkStartInfo,
                         _In_ DXGKRNL_INTERFACE *pDxgkInterface,
                         _Out_ ULONG *pNumberOfViews,
                         _Out_ ULONG *pNumberOfChildren);
    NTSTATUS StopDevice(VOID);
    VOID ResetDevice(VOID);
    NTSTATUS DispatchIoRequest(_In_ ULONG VidPnSourceId, _In_ VIDEO_REQUEST_PACKET *pVideoRequestPacket);
    NTSTATUS SetPowerState(_In_ ULONG HardwareUid,
                           _In_ DEVICE_POWER_STATE DevicePowerState,
                           _In_ POWER_ACTION ActionType);
    NTSTATUS QueryChildRelations(_Out_writes_bytes_(ChildRelationsSize) DXGK_CHILD_DESCRIPTOR *pChildRelations,
                                 _In_ ULONG ChildRelationsSize);
    NTSTATUS QueryChildStatus(_Inout_ DXGK_CHILD_STATUS *pChildStatus, _In_ BOOLEAN NonDestructiveOnly);
    NTSTATUS QueryDeviceDescriptor(_In_ ULONG ChildUid, _Inout_ DXGK_DEVICE_DESCRIPTOR *pDeviceDescriptor);
    BOOLEAN InterruptRoutine(_In_ ULONG MessageNumber);
    VOID DpcRoutine(VOID);
    NTSTATUS QueryAdapterInfo(_In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo);
    NTSTATUS SetPointerPosition(_In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition);
    NTSTATUS SetPointerShape(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape);
    NTSTATUS ControlInterrupt(_In_ CONST DXGK_INTERRUPT_TYPE InterruptType, _In_ BOOLEAN Enable);
    NTSTATUS GetScanLine(_Inout_ DXGKARG_GETSCANLINE *pGetScanLine);
    NTSTATUS Escape(_In_ CONST DXGKARG_ESCAPE *pEscape);
    NTSTATUS PresentDisplayOnly(_In_ CONST DXGKARG_PRESENT_DISPLAYONLY *pPresentDisplayOnly);
    NTSTATUS QueryInterface(_In_ CONST PQUERY_INTERFACE QueryInterface);
    NTSTATUS IsSupportedVidPn(_Inout_ DXGKARG_ISSUPPORTEDVIDPN *pIsSupportedVidPn);
    NTSTATUS RecommendFunctionalVidPn(_In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *CONST pRecommendFunctionalVidPn);
    NTSTATUS RecommendVidPnTopology(_In_ CONST DXGKARG_RECOMMENDVIDPNTOPOLOGY *CONST pRecommendVidPnTopology);
    NTSTATUS RecommendMonitorModes(_In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes);
    NTSTATUS EnumVidPnCofuncModality(_In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *CONST pEnumCofuncModality);
    NTSTATUS SetVidPnSourceVisibility(_In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility);
    NTSTATUS CommitVidPn(_In_ CONST DXGKARG_COMMITVIDPN *CONST pCommitVidPn);
    NTSTATUS
    UpdateActiveVidPnPresentPath(_In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *CONST pUpdateActiveVidPnPresentPath);
    NTSTATUS QueryVidPnHWCapability(_Inout_ DXGKARG_QUERYVIDPNHWCAPABILITY *pVidPnHWCaps);
    NTSTATUS StopDeviceAndReleasePostDisplayOwnership(_In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                      _Out_ DXGK_DISPLAY_INFORMATION *pDisplayInfo);
    NTSTATUS SystemDisplayEnable(_In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                 _In_ PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
                                 _Out_ UINT *pWidth,
                                 _Out_ UINT *pHeight,
                                 _Out_ D3DDDIFORMAT *pColorFormat);
    VOID SystemDisplayWrite(_In_reads_bytes_(SourceHeight *SourceStride) VOID *pSource,
                            _In_ UINT SourceWidth,
                            _In_ UINT SourceHeight,
                            _In_ UINT SourceStride,
                            _In_ INT PositionX,
                            _In_ INT PositionY);
    NTSTATUS SetRegisterConfigInfo(USHORT Width, USHORT Height);

    PDXGKRNL_INTERFACE GetDxgkInterface(void)
    {
        return &m_DxgkInterface;
    }

  private:
    void DeleteAdapter(void);
    static BOOLEAN DetachAdapterCb(PVOID Context);
    NTSTATUS StartAdapter(_In_ DXGK_START_INFO *pDxgkStartInfo,
                          _In_ DXGKRNL_INTERFACE *pDxgkInterface,
                          _Out_ ULONG *pNumberOfViews,
                          _Out_ ULONG *pNumberOfChildren);
    BOOLEAN CheckHardware();
    NTSTATUS WriteRegistryString(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PCSTR pszValue);
    NTSTATUS WriteRegistryDWORD(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PDWORD pdwValue);
    NTSTATUS ReadRegistryDWORD(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _Inout_ PDWORD pdwValue);
    NTSTATUS ReadSourceState(D3DKMDT_HVIDPN hVidPn,
                             _In_ CONST DXGK_VIDPN_INTERFACE *pVidPnInterface,
                             D3DKMDT_HVIDPNTOPOLOGY hVidPnTopology,
                             _In_ CONST DXGK_VIDPNTOPOLOGY_INTERFACE *pVidPnTopologyInterface,
                             D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                             _Out_ PVIOGPU_SOURCE_STATE pState);
    NTSTATUS AddSingleMonitorMode(_In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes);
    NTSTATUS AddMonitorMode(D3DKMDT_HMONITORSOURCEMODESET hMonitorSourceModeSet,
                            _In_ CONST DXGK_MONITORSOURCEMODESET_INTERFACE *pMonitorSourceModeSetInterface,
                            _In_ CONST VIOGPU_DISP_MODE *pMode,
                            D3DKMDT_MODE_PREFERENCE Preference);
    VOID AddMissingMonitorModes(D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId);
    NTSTATUS GetOfferedModes(UINT ScanoutId,
                             _In_opt_ CONST D3DKMDT_2DREGION *pPinnedSize,
                             VIOGPU_DISP_MODE (&Modes)[VIOGPU_MAX_MODES + 1],
                             _Out_ PULONG pCount);
    NTSTATUS GetPinnedTargetSize(D3DKMDT_HVIDPN hVidPn,
                                 _In_ CONST DXGK_VIDPN_INTERFACE *pVidPnInterface,
                                 D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                 _Out_ D3DKMDT_2DREGION *pSize,
                                 _Out_ PBOOLEAN pPinned,
                                 _Out_opt_ PULONG pRefreshRate = NULL);
    NTSTATUS AddSingleSourceMode(_In_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pVidPnSourceModeSetInterface,
                                 D3DKMDT_HVIDPNSOURCEMODESET hVidPnSourceModeSet,
                                 UINT ScanoutId,
                                 _In_opt_ CONST D3DKMDT_2DREGION *pPinnedTargetSize);
    NTSTATUS AddSingleTargetMode(_In_ CONST DXGK_VIDPNTARGETMODESET_INTERFACE *pVidPnTargetModeSetInterface,
                                 D3DKMDT_HVIDPNTARGETMODESET hVidPnTargetModeSet,
                                 UINT ScanoutId,
                                 _In_opt_ CONST D3DKMDT_2DREGION *pPinnedSourceSize);
    NTSTATUS IsVidPnSourceModeFieldsValid(CONST D3DKMDT_VIDPN_SOURCE_MODE *pSourceMode) const;
    NTSTATUS IsVidPnPathFieldsValid(CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath) const;
    NTSTATUS SetRegisterInfo(_In_ ULONG Id, _In_ DWORD MemSize);
    NTSTATUS GetRegisterInfo(void);
    VOID BuildVideoSignalInfo(D3DKMDT_VIDEO_SIGNAL_INFO *pVideoSignalInfo, PVIOGPU_DISP_MODE pModeInfo);
};
