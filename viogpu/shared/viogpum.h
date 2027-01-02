/*
 * Copyright (C) 2019-2020 Red Hat, Inc.
 *
 * Written By: Vadim Rozenfeld <vrozenfe@redhat.com>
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

#define VIOGPU_GET_DEVICE_ID         0x00
#define VIOGPU_GET_CUSTOM_RESOLUTION 0x01
#define VIOGPU_SET_CUSTOM_RESOLUTION 0x02
#define VIOGPU_GET_SOURCE_RESOLUTION 0x03
#define VIOGPU_SET_SOURCE_APPLIED    0x04
#define VIOGPU_GET_SOURCE_POSITION   0x05
// The layouts per source the driver keeps an applied generation for, the oldest forgotten first.
#define VIOGPU_APPLIED_LAYOUTS       4

#pragma pack(1)
typedef struct _VIOGPU_DISP_MODE
{
    USHORT XResolution;
    USHORT YResolution;
} VIOGPU_DISP_MODE, *PVIOGPU_DISP_MODE;
#pragma pack()

// VIOGPU_GET_SOURCE_RESOLUTION: the size a helper gives the display one VidPN source drives, and its generation.
// SourceId is the source as DISPLAYCONFIG_PATH_SOURCE_INFO.id and D3DKMT_OPENADAPTERFROMHDC.VidPnSourceId name it;
// ScanoutId is the scanout the answer is for, the target of the source's path, which DISPLAYCONFIG_PATH_TARGET_INFO.id
// names. The size is the display's custom mode: the host's size, raised to 640x480 without FlexResolution, or the size
// VIOGPU_SET_CUSTOM_RESOLUTION set since. Size and generation are the display's, not the source's: when Windows moves
// the source to another display, the answer is that display's. The generation changes with each change of the size
// and each plug-in, to a value no display of the device has had since the device started, and is never 0. A helper
// applies a size whose generation differs from the last one it applied to the display, and otherwise leaves the size
// the user chose alone.
//
// The driver keeps that last generation for the helper, so that a helper started again, after a logoff or a disconnect
// of the console, still leaves the user's size alone. Layout is the helper's key for the set of active paths: Windows
// keeps a display's mode per layout, so a size applied in one layout is not in another. The answer's Applied is the
// generation VIOGPU_SET_SOURCE_APPLIED last recorded for the source in Layout, 0 for none. The driver keeps the last
// VIOGPU_APPLIED_LAYOUTS layouts per source, and forgets them when the device starts again, with its generations.
// VIOGPU_SET_SOURCE_APPLIED takes SourceId, Layout and Generation.
//
// The escape fails with STATUS_INVALID_PARAMETER for a source the device does not have, the
// status a driver without the escape gives: every device has source 0, so only source 0 tells the two apart. It fails
// with STATUS_DEVICE_NOT_CONNECTED while the source drives no connected display. VIOGPU_GET_CUSTOM_RESOLUTION and
// VIOGPU_SET_CUSTOM_RESOLUTION name no display: they act on the one display connected, or on display 0 while none is,
// and fail with STATUS_NOT_SUPPORTED while several are. Every escape fails with STATUS_INVALID_BUFFER_SIZE when
// DataLength or the buffer is shorter than its data.
#pragma pack(1)
typedef struct _VIOGPU_SOURCE_MODE
{
    ULONG SourceId;
    VIOGPU_DISP_MODE Resolution;
    ULONG Generation;
    ULONG ScanoutId;
    ULONGLONG Layout;
    ULONG Applied;
} VIOGPU_SOURCE_MODE, *PVIOGPU_SOURCE_MODE;
#pragma pack()

// VIOGPU_GET_SOURCE_POSITION: the place, in the host's layout, of the display one VidPN source drives. SourceId is as
// VIOGPU_SOURCE_MODE's, and the escape fails as VIOGPU_GET_SOURCE_RESOLUTION does. Only the offsets between displays
// mean something: the host's layout may start anywhere, and a host that has none puts every display at the same place.
#pragma pack(1)
typedef struct _VIOGPU_SOURCE_POSITION
{
    ULONG SourceId;
    LONG X;
    LONG Y;
} VIOGPU_SOURCE_POSITION, *PVIOGPU_SOURCE_POSITION;
#pragma pack()

#pragma pack(1)
typedef struct _VIOGPU_ESCAPE
{
    USHORT Type;
    USHORT DataLength;
    union {
        ULONG Id;
        VIOGPU_DISP_MODE Resolution;
        VIOGPU_SOURCE_MODE SourceMode;
        VIOGPU_SOURCE_POSITION SourcePosition;
    } DUMMYUNIONNAME;
} VIOGPU_ESCAPE, *PVIOGPU_ESCAPE;
#pragma pack()

// What viogpu3d answers to KMTQAITYPE_UMDRIVERPRIVATE, for its user-mode drivers. The layout is that of the viogpu3d of
// Max (max8rr8) and of utmapp/viogpu-wddm, so that the drivers made for those read it too.
#define VIOGPU_IAM 0x56696f475055 // "VioGPU"
// The version of all that this file says between viogpu3d and its user-mode drivers, in Flags.Contract. It changes when
// a user-mode driver made for the one before would no longer work, and not for an addition that the other flags tell. A
// user-mode driver refuses to work with a version it does not know, and says so. A driver that does not say has 0.
#define VIOGPU_CONTRACT_VERSION 2
// The engines of viogpu3d that not every host or Windows has, each there when its flag says so. A user-mode driver
// that does not find one uses engine 0, which is always there: it takes the same submissions, and the presents.
//
// HwQueues: this one only takes the contexts that are made with HwQueueSupported (D3DKMTCreateHwQueue), and engine 0
// only the others. HwQueuePresent is never set: a program presents on a context of engine 0.
#define VIOGPU_HW_QUEUE_NODE     2
// VideoNode and VideoEncodeNode: the same kind, for the contexts that decode video, and those that encode it. Whether
// the host can do it is for its protocol to say.
#define VIOGPU_VIDEO_NODE        3
#define VIOGPU_VIDEO_ENCODE_NODE 4
typedef struct _VIOGPU_ADAPTERINFO
{
    ULONGLONG IamVioGPU; // VIOGPU_IAM
    struct
    {
        UINT Supports3d : 1; // contexts and blob resources
        UINT HasShmem : 1;   // memory shared with the host
        UINT Wddm2 : 1;      // virtual addresses of the GPU
        UINT HwQueues : 1;
        UINT HwQueuePresent : 1;
        UINT VideoNode : 1;
        UINT VideoEncodeNode : 1;
        UINT StopCommands : 1; // VIOGPU_SET_STOP_COMMANDS
        UINT CardSize : 1;     // VIOGPU_SET_CARD_SIZE
        UINT Reserved : 15;
        UINT Contract : 8; // VIOGPU_CONTRACT_VERSION, at the end: the others may add flags after theirs
    } Flags;
    // A bit for each protocol the host has, 1 << its capset id, whether the driver knows it or not.
    ULONGLONG SupportedCapsetIDs;
    LUID AdapterLuid;
} VIOGPU_ADAPTERINFO;
C_ASSERT(sizeof(VIOGPU_ADAPTERINFO) == 32);

// The escapes of the user-mode drivers of viogpu3d. Their data follows the header of VIOGPU_ESCAPE, at Id, and
// DataLength is at least its size. The numbers and layouts are also those of Max and of utmapp/viogpu-wddm.
//
// VIOGPU_GET_CAPS has the number of VIOGPU_SET_CUSTOM_RESOLUTION, which the helpers send: viogpu3d tells them apart by
// DataLength, 4 for the helpers' and 20 for this one.
#define VIOGPU_GET_CAPS  0x02
#define VIOGPU_CTX_INIT  0x200

// What the host says of a protocol it has: Size bytes at most are written at Capset.
#pragma pack(1)
typedef struct _VIOGPU_CAPSET_REQ
{
    ULONG CapsetId;
    ULONG Version;
    ULONG Size;
    ULONGLONG Capset; // the address in the calling program, of 32 or 64 bits
} VIOGPU_CAPSET_REQ;
#pragma pack()

// Makes the context of the device the escape is sent on, one at most, which speaks the protocol CapsetID. It ends with
// the device.
#pragma pack(1)
typedef struct _VIOGPU_CTX_INIT_REQ
{
    UINT CapsetID;
    UINT NumRings;
    UCHAR DebugName[64];
    UINT CtxId; // out: the number of the context for the host
} VIOGPU_CTX_INIT_REQ;
#pragma pack()

// Commands of the protocol that make the host stop what the context runs, for the driver to send, as they are, when the
// device ends, and when its work has stuck an engine. The driver does not know the protocol, and the host goes on with
// the work of a program that has ended. They go to the context itself, on no ring, before anything that waits for its
// work, and once at most: the context is not to be used after them. They replace the ones given before, and with Size 0
// there are none any more. After VIOGPU_CTX_INIT, on the same device.
#define VIOGPU_SET_STOP_COMMANDS 0x201
#define VIOGPU_STOP_COMMANDS_MAX 0x1000
#pragma pack(1)
typedef struct _VIOGPU_STOP_COMMANDS_REQ
{
    ULONG Size; // of Commands, in bytes, a multiple of 4
    UCHAR Commands[ANYSIZE_ARRAY];
} VIOGPU_STOP_COMMANDS_REQ;
#pragma pack()
C_ASSERT(sizeof(VIOGPU_CAPSET_REQ) == 20);
C_ASSERT(FIELD_OFFSET(VIOGPU_STOP_COMMANDS_REQ, Commands) == 4);

// How much memory the card of the host has, in bytes, as its protocol tells: the driver does not know the protocol, and
// has to tell Windows when the adapter starts, before any program runs. It keeps the size for the next start, unless
// VideoMemorySize in the registry key of the adapter says another. Only the first one counts until then.
#define VIOGPU_SET_CARD_SIZE 0x202
#pragma pack(1)
typedef struct _VIOGPU_CARD_SIZE_REQ
{
    ULONGLONG Size;
} VIOGPU_CARD_SIZE_REQ;
#pragma pack()
C_ASSERT(sizeof(VIOGPU_CARD_SIZE_REQ) == 8);
C_ASSERT(sizeof(VIOGPU_CTX_INIT_REQ) == 76);

// The private data with which a user-mode driver of viogpu3d asks for memory of the host (D3DKMTCreateAllocation2), for
// the context of its device. The layouts are also those of Max and of utmapp/viogpu-wddm, whose type 0, a resource of
// virgl, is not supported: its room is kept.
#define VIOGPU_RESOURCE_TYPE_BLOB      1
// Memory that other devices, of this program or of others, may open. Windows gives them the private data as it was
// written here, so they know what is in it. The processor does not see it, but for an image for the screen.
#define VIOGPU_RESOURCE_TYPE_SHARED    3
#define VIOGPU_BLOB_MEM_HOST3D         0x0002
// The processor may look at the memory, which goes in the memory shared with the host. Windows itself shows it to the
// program that made the allocation: make it resident (D3DKMTMakeResident), wait for that, then lock it (D3DKMTLock2).
// Without the flag D3DKMTLock2 is refused.
#define VIOGPU_BLOB_FLAG_USE_MAPPABLE  0x0001
#define VIOGPU_BLOB_FLAG_USE_SHAREABLE 0x0002
#pragma pack(1)
typedef struct _VIOGPU_RESOURCE_BLOB_OPTIONS
{
    ULONG blob_mem;
    ULONG blob_flags;
    ULONGLONG blob_id; // the name of the memory in the protocol of the context
} VIOGPU_RESOURCE_BLOB_OPTIONS;

typedef struct _VIOGPU_BLOB_INFO
{
    ULONG width;
    ULONG height;
    ULONG format; // enum virtio_gpu_formats
    ULONG bind;
    ULONG strides[4];
    ULONG offsets[4];
} VIOGPU_BLOB_INFO;

// The driver uses blob_id and create_ctx_id, and tells Windows width, height and format. With primary, not 0, the image
// is for the screen: ScanoutInfo says how the host reads it, in one plane of 32-bit pixels, a row after the other, as
// VIRTIO_GPU_CMD_SET_SCANOUT_BLOB has no word for any other layout. It is refused when that does not fit in the memory.
// The driver adds VIOGPU_BLOB_FLAG_USE_MAPPABLE for the host, which has to be able to map the memory of blob_id.
//
// With VIOGPU_SHARED_TO_COPY in primary, the image is not for the screen, but is described and placed in the same way:
// it may be the source of a present that copies (D3DKMTPresent with Blt). The processor does the copy, which is slow
// unless the host has the image in system memory, and changes no color: what Windows copies to is B8G8R8X8, and the
// image has the colors of the screen, sRGB. The image has to be resident, as for a submission.
#define VIOGPU_SHARED_FOR_SCREEN 1
#define VIOGPU_SHARED_TO_COPY    2
// The rest is for the one that opens it; no two drivers have to agree on it but those of the same protocol.
typedef struct _VIOGPU_RESOURCE_SHARED_OPTIONS
{
    ULONGLONG blob_id;
    ULONG create_ctx_id; // 0, or the context of the device that creates it
    ULONG primary; // 0, or VIOGPU_SHARED_*
    VIOGPU_BLOB_INFO ScanoutInfo;
    ULONG width;
    ULONG height;
    ULONG mip_levels;
    ULONG array_size;
    ULONG format; // DXGI_FORMAT
    ULONG sample_count;
    ULONG usage;
    ULONG bind_flags;
    ULONG cpu_access_flags;
    ULONG misc_flags;
    ULONG texture_layout;
    ULONG plane_count;
    ULONGLONG modifier; // of DRM
    ULONGLONG allocation_size;
    struct
    {
        ULONGLONG offset;
        ULONGLONG pitch;
    } planes[4];
} VIOGPU_RESOURCE_SHARED_OPTIONS;

typedef struct _VIOGPU_CREATE_MEMORY
{
    ULONG Type; // VIOGPU_RESOURCE_TYPE_BLOB or VIOGPU_RESOURCE_TYPE_SHARED
    union {
        VIOGPU_RESOURCE_BLOB_OPTIONS Blob;
        VIOGPU_RESOURCE_SHARED_OPTIONS Shared;
        UCHAR Room[192];
    };
    ULONGLONG Size;
    ULONGLONG LookupCookie; // not used
    // Bytes that follow: commands of the protocol, which the host runs in the context right before it makes the memory.
    ULONG CmdSize;
} VIOGPU_CREATE_MEMORY;
#pragma pack()
#define VIOGPU_CREATE_CMD_MAX 0x4000
C_ASSERT(sizeof(VIOGPU_RESOURCE_SHARED_OPTIONS) == 192);
C_ASSERT(FIELD_OFFSET(VIOGPU_CREATE_MEMORY, Size) == 196);
C_ASSERT(sizeof(VIOGPU_CREATE_MEMORY) == 216);

// What the host has for an allocation. Those who made the layouts also have 0x100 and 0x103, which show the memory to
// the program and undo that: not supported from version 2 of the contract (VIOGPU_BLOB_FLAG_USE_MAPPABLE).
#define VIOGPU_RES_QUERY 0x104
#pragma pack(1)
typedef struct _VIOGPU_RES_INFO_REQ
{
    UINT ResHandle; // in: the D3DKMT_HANDLE of the allocation, on the device the escape is sent on
    ULONG Id;       // out: the number of the resource for the host
    BOOL IsBlob;
    BOOL IsCreated; // out: the host has it
    BOOL InfoValid; // out: FALSE, Info is not filled
    ULONG Info[12];
    ULONG BlobMem;
    ULONGLONG BlobId;
    ULONGLONG Size;
    ULONGLONG UserVa;       // out: 0
    ULONGLONG LookupCookie; // not used
} VIOGPU_RES_INFO_REQ;
#pragma pack()
C_ASSERT(sizeof(VIOGPU_RES_INFO_REQ) == 104);

// The private data with which a user-mode driver of viogpu3d submits work (D3DKMTSubmitCommand), on a context with
// virtual addresses. The commands are in there, and the command buffer is not read. The layouts are also those of Max
// and of utmapp/viogpu-wddm. Body holds one VIOGPU_COMMAND_HDR, then Size bytes of commands of the protocol of the
// device's context, a multiple of 4. Anything else is refused, and the device is then lost for the program.
//
// Without private data a submission does nothing, and ends in its turn.
#define VIOGPU_DMA_PRIV_MAGIC        0x56503244 // 'VP2D'
#define VIOGPU_DMA_PRIV_SIZE_VIRTUAL 0x10000    // the most private data, all included
#define VIOGPU_CMD_SUBMIT            0x1
// The commands are for the ring RingIdx of the context, and end when that ring has done them. Ring 0 is for what the
// host does without its GPU, as in the protocols that have rings. It says nothing of whether the GPU goes on, so that
// the driver does not count it when it looks for a program that holds the GPU. Without this flag it is the same.
#define VIOGPU_EXECBUF_RING_IDX      0x04
// Accepted without effect: a submission always ends when the host has finished it.
#define VIOGPU_EXECBUF_ASYNC         0x10
#define VIOGPU_MAX_RINGS             64
#pragma pack(1)
typedef struct _VIOGPU_COMMAND_HDR
{
    UINT Type; // VIOGPU_CMD_SUBMIT
    UINT Size;
    UINT Flags;
    UINT RingIdx;
} VIOGPU_COMMAND_HDR;

typedef struct _VIOGPU_DMA_PRIVATE
{
    ULONGLONG Reserved;
    ULONG Magic;
    ULONG BodySize;
    UCHAR Body[ANYSIZE_ARRAY];
} VIOGPU_DMA_PRIVATE;
#pragma pack()
C_ASSERT(sizeof(VIOGPU_COMMAND_HDR) == 16);
C_ASSERT(FIELD_OFFSET(VIOGPU_DMA_PRIVATE, Body) == 16);

// The layout helpers and drivers of other builds share. Helpers built before VIOGPU_GET_SOURCE_RESOLUTION send an
// 8-byte VIOGPU_ESCAPE: the data of the escapes they know fits in it.
C_ASSERT(sizeof(VIOGPU_DISP_MODE) == 4);
C_ASSERT(FIELD_OFFSET(VIOGPU_ESCAPE, Id) == 4);
C_ASSERT(FIELD_OFFSET(VIOGPU_ESCAPE, Resolution) + sizeof(VIOGPU_DISP_MODE) <= 8);
C_ASSERT(sizeof(VIOGPU_SOURCE_MODE) == 28);
C_ASSERT(sizeof(VIOGPU_SOURCE_POSITION) == 12);

#define BASE_NAMED_OBJECTS    L"\\BaseNamedObjects\\"
#define GLOBAL_OBJECTS        L"Global\\"
// The driver's resolution events, in the global namespace, made by VIOGPU_GET_DEVICE_ID:
// RESOLUTION_EVENT_NAME<device id>, which the driver pulses, and RESOLUTION_EVENT_NAME<device id>_<VidPN source id>,
// an auto-reset event per source, which stays set until a wait on it returns, and so wakes one thread. The driver
// signals all of them when a display change leaves a display connected and when VIOGPU_SET_CUSTOM_RESOLUTION changes a
// size, and a source's own when Windows moves the source to another display, or onto one.
#define RESOLUTION_EVENT_NAME L"VioGpuResolutionEvent"
