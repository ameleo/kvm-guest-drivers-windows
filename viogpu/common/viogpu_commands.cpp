/*
 * Copyright (C) 2019-2020 Red Hat, Inc.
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

#include "viogpu_commands.h"
#include "baseobj.h"
#if !DBG
#include "viogpu_commands.tmh"
#endif

PAGED_CODE_SEG_BEGIN

BOOLEAN VioGpuCommands::ScanoutSize(PGPU_RESP_DISP_INFO resp, UINT id, PULONG xres, PULONG yres)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (resp->pmodes[id].enabled)
    {
        DbgPrint(TRACE_LEVEL_VERBOSE,
                 ("output %d: %dx%d+%d+%d\n",
                  id,
                  resp->pmodes[id].r.width,
                  resp->pmodes[id].r.height,
                  resp->pmodes[id].r.x,
                  resp->pmodes[id].r.y));
        *xres = resp->pmodes[id].r.width;
        *yres = resp->pmodes[id].r.height;
    }
    else
    {
        DbgPrint(TRACE_LEVEL_VERBOSE, ("output %d: disabled\n", id));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return TRUE;
}

// late, if given, gets the outcome of a read whose answer came too late (VioGpuQueue::SendAndWait).
NTSTATUS VioGpuCommands::GetDisplayInfo(PGPU_RESP_DISP_INFO info, PVIOGPU_COMPLETE late, PVOID ctx)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_CTRL_HDR cmd;
    PGPU_VBUFFER vbuf;
    NTSTATUS status;

    cmd = (PGPU_CTRL_HDR)AllocCmdResp(&vbuf,
                                      sizeof(GPU_CTRL_HDR),
                                      sizeof(GPU_RESP_DISP_INFO),
                                      VIRTIO_GPU_RESP_OK_DISPLAY_INFO);
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(GPU_CTRL_HDR));

    cmd->type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

    status = SendAndWait(m_pCtrl, vbuf, 0, info, sizeof(*info), late, ctx);
    if (!NT_SUCCESS(status))
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("---> Failed to ask display info, status 0x%x\n", status));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return status;
}

// late as GetDisplayInfo's.
NTSTATUS VioGpuCommands::GetEdid(UINT id, PGPU_RESP_EDID edid, PVIOGPU_COMPLETE late, PVOID ctx)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_CMD_GET_EDID cmd;
    PGPU_VBUFFER vbuf;
    NTSTATUS status;

    cmd = (PGPU_CMD_GET_EDID)AllocCmdResp(&vbuf,
                                          sizeof(GPU_CMD_GET_EDID),
                                          sizeof(GPU_RESP_EDID),
                                          VIRTIO_GPU_RESP_OK_EDID);
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(GPU_CMD_GET_EDID));

    cmd->hdr.type = VIRTIO_GPU_CMD_GET_EDID;
    cmd->scanout = id;

    status = SendAndWait(m_pCtrl, vbuf, 0, edid, sizeof(*edid), late, ctx);
    if (!NT_SUCCESS(status))
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("---> Failed to get edid info, status 0x%x\n", status));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return status;
}

// Asks the host about one of the protocols it has, by its place in the host's list, from 0 to num_capsets - 1.
NTSTATUS VioGpuCommands::GetCapsetInfo(UINT index, PGPU_RESP_CAPSET_INFO info)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_CMD_GET_CAPSET_INFO cmd = (PGPU_CMD_GET_CAPSET_INFO)AllocCmdResp(&vbuf,
                                                                         sizeof(*cmd),
                                                                         sizeof(*info),
                                                                         VIRTIO_GPU_RESP_OK_CAPSET_INFO);
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_GET_CAPSET_INFO;
    cmd->capset_index = index;

    return SendAndWait(m_pCtrl, vbuf, 0, info, sizeof(*info));
}

// Reads what the host says of one of its protocols, which means something to the user-mode driver of the protocol only.
// size is that of capset, the header of the answer included.
NTSTATUS VioGpuCommands::GetCapset(UINT id, UINT version, PGPU_RESP_CAPSET capset, ULONG size)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_CMD_GET_CAPSET cmd =
        (PGPU_CMD_GET_CAPSET)AllocCmdResp(&vbuf, sizeof(*cmd), (int)size, VIRTIO_GPU_RESP_OK_CAPSET);
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_GET_CAPSET;
    cmd->capset_id = id;
    cmd->capset_version = version;

    return SendAndWait(m_pCtrl, vbuf, 0, capset, size);
}

// Makes a context that speaks the protocol capset_id. The name is for the host's logs.
NTSTATUS VioGpuCommands::CtxCreate(UINT ctx_id, UINT capset_id, _In_reads_(length) CONST UCHAR *name, ULONG length)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_CMD_CTX_CREATE cmd = (PGPU_CMD_CTX_CREATE)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_CTX_CREATE;
    cmd->hdr.ctx_id = ctx_id;
    cmd->context_init = capset_id;
    cmd->nlen = min(length, (ULONG)sizeof(cmd->debug_name));
    RtlCopyMemory(cmd->debug_name, name, cmd->nlen);

    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

NTSTATUS VioGpuCommands::CtxDestroy(UINT ctx_id)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_CMD_CTX_DESTROY cmd = (PGPU_CMD_CTX_DESTROY)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_CTX_DESTROY;
    cmd->hdr.ctx_id = ctx_id;

    return Send(m_pCtrl, vbuf);
}

// Lets a context use a resource, or no longer.
NTSTATUS VioGpuCommands::CtxAttachResource(UINT ctx_id, UINT res_id, BOOLEAN attach)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_CMD_CTX_RESOURCE cmd = (PGPU_CMD_CTX_RESOURCE)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = attach ? VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE : VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE;
    cmd->hdr.ctx_id = ctx_id;
    cmd->resource_id = res_id;

    return Send(m_pCtrl, vbuf);
}

// The command that gives a context size bytes of commands in the words of its protocol, with a copy of them.
PGPU_CMD_SUBMIT VioGpuCommands::AllocSubmit(PGPU_VBUFFER *buf, UINT ctx_id, CONST VOID *commands, ULONG size)
{
    PAGED_CODE();

    PGPU_CMD_SUBMIT cmd = (PGPU_CMD_SUBMIT)AllocCmd(buf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return NULL;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));
    PVOID payload = m_pCtrl->AllocPayload(*buf, size);
    if (payload == NULL)
    {
        m_pCtrl->ReleaseBuffer(*buf);
        return NULL;
    }
    RtlCopyMemory(payload, commands, size);

    cmd->hdr.type = VIRTIO_GPU_CMD_SUBMIT_3D;
    cmd->hdr.ctx_id = ctx_id;
    cmd->size = size;
    return cmd;
}

// Gives a context commands, and waits until the host has taken them.
NTSTATUS VioGpuCommands::Submit3D(UINT ctx_id, _In_reads_bytes_(size) CONST VOID *commands, ULONG size)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    if (AllocSubmit(&vbuf, ctx_id, commands, size) == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

// Gives a context commands, and does not wait.
NTSTATUS VioGpuCommands::Submit3DAsync(UINT ctx_id, _In_reads_bytes_(size) CONST VOID *commands, ULONG size)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    if (AllocSubmit(&vbuf, ctx_id, commands, size) == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return Send(m_pCtrl, vbuf);
}

// Gives a context commands, on one of its rings, or on none when ring is negative, and does not wait: complete runs
// once the host has finished them, as for VioGpuQueue::Send. It never runs when this fails.
NTSTATUS VioGpuCommands::Submit3DFenced(UINT ctx_id,
                                        INT ring,
                                        _In_reads_bytes_(size) CONST VOID *commands,
                                        ULONG size,
                                        PVIOGPU_COMPLETE complete,
                                        PVOID ctx)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_CMD_SUBMIT cmd = AllocSubmit(&vbuf, ctx_id, commands, size);
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (ring >= 0)
    {
        cmd->hdr.flags = VIRTIO_GPU_FLAG_RING_IDX;
        cmd->hdr.ring_idx = (UCHAR)ring;
    }
    return m_pCtrl->Send(vbuf, VIOGPU_SEND_FENCE, complete, ctx, m_Deadline);
}

// Makes a resource of memory that the context has on the host, under a name of its protocol, blob_id.
NTSTATUS VioGpuCommands::ResourceCreateHostBlob(UINT ctx_id,
                                                UINT res_id,
                                                UINT flags,
                                                ULONGLONG blob_id,
                                                ULONGLONG size)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_RES_CREATE_BLOB cmd = (PGPU_RES_CREATE_BLOB)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
    cmd->hdr.ctx_id = ctx_id;
    cmd->resource_id = res_id;
    cmd->blob_mem = VIRTIO_GPU_BLOB_MEM_HOST3D;
    cmd->blob_flags = flags;
    cmd->blob_id = blob_id;
    cmd->size = size;

    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

// Shows a blob resource of the host in the shared memory, from offset on. map_info tells how to cache it there.
NTSTATUS VioGpuCommands::ResourceMapBlob(UINT res_id, ULONGLONG offset, _Out_ PULONG map_info)
{
    PAGED_CODE();

    *map_info = 0;
    PGPU_VBUFFER vbuf;
    PGPU_RES_MAP_BLOB cmd = (PGPU_RES_MAP_BLOB)AllocCmdResp(&vbuf,
                                                            sizeof(*cmd),
                                                            sizeof(GPU_RESP_MAP_INFO),
                                                            VIRTIO_GPU_RESP_OK_MAP_INFO);
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB;
    cmd->resource_id = res_id;
    cmd->offset = offset;

    GPU_RESP_MAP_INFO answer = {};
    NTSTATUS status = SendAndWait(m_pCtrl, vbuf, 0, &answer, sizeof(answer));
    if (NT_SUCCESS(status))
    {
        *map_info = answer.map_info;
    }
    return status;
}

// Takes it away. Once the host has answered, its place shows nothing.
NTSTATUS VioGpuCommands::ResourceUnmapBlob(UINT res_id)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_RES_UNMAP_BLOB cmd = (PGPU_RES_UNMAP_BLOB)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB;
    cmd->resource_id = res_id;

    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

// Copies the EDID an answer to GET_EDID carries, which starts at its first byte, as many bytes as the host says it
// returned and at most size. The rest of edid is cleared.
BOOLEAN VioGpuCommands::CopyEdid(PGPU_RESP_EDID resp, PBYTE edid, ULONG size, PULONG copied)
{
    PAGED_CODE();

    ULONG count = min(min(size, resp->size), (ULONG)sizeof(resp->edid));
    RtlCopyMemory(edid, resp->edid, count);
    RtlZeroMemory(edid + count, size - count);
    *copied = count;
    return TRUE;
}

NTSTATUS VioGpuCommands::ResourceCreate2D(UINT res_id, UINT format, UINT width, UINT height)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_CREATE_2D cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_CREATE_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    cmd->resource_id = res_id;
    cmd->format = format;
    cmd->width = width;
    cmd->height = height;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    // Waited for: the host may refuse the memory (VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY), which the next command would only
    // report as a missing resource.
    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

NTSTATUS VioGpuCommands::ResourceFlush(UINT res_id, UINT width, UINT height, UINT x, UINT y)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    PGPU_RES_FLUSH cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_FLUSH)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    cmd->resource_id = res_id;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->r.x = x;
    cmd->r.y = y;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return Send(m_pCtrl, vbuf);
}

// Uploads the width x height rectangle at the top left of a resource's backing, fenced, and waits for room and for the
// answer: a host that processes commands asynchronously answers a fenced one once it is complete. The device's error
// answer, as for a resource it does not have, is the outcome. STATUS_DEVICE_BUSY: nothing was sent. STATUS_IO_TIMEOUT:
// the transfer is on the ring, and late gets its outcome later (VioGpuQueue::SendAndWait).
NTSTATUS VioGpuCommands::TransferToHost2DAndWait(UINT res_id, UINT width, UINT height, PVIOGPU_COMPLETE late, PVOID ctx)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_RES_TRANSF_TO_HOST_2D cmd = (PGPU_RES_TRANSF_TO_HOST_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    cmd->resource_id = res_id;
    cmd->r.width = width;
    cmd->r.height = height;

    return SendAndWait(m_pCtrl, vbuf, VIOGPU_SEND_FENCE, NULL, 0, late, ctx);
}

NTSTATUS VioGpuCommands::TransferToHost2D(UINT res_id, ULONG offset, UINT width, UINT height, UINT x, UINT y)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    PGPU_RES_TRANSF_TO_HOST_2D cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_TRANSF_TO_HOST_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    cmd->resource_id = res_id;
    cmd->offset = offset;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->r.x = x;
    cmd->r.y = y;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return Send(m_pCtrl, vbuf);
}

// Gives a command the guest pages that sgl lists as its payload, an entry per run. Without memory for it the command's
// buffer is released.
BOOLEAN VioGpuCommands::AddMemEntries(PGPU_VBUFFER buf, PSCATTER_GATHER_LIST sgl)
{
    PAGED_CODE();

    UINT nents = sgl->NumberOfElements;
    PGPU_MEM_ENTRY ents = (PGPU_MEM_ENTRY)m_pCtrl->AllocPayload(buf, sizeof(*ents) * nents);
    if (ents == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s no memory for %u entries\n", __FUNCTION__, nents));
        m_pCtrl->ReleaseBuffer(buf);
        return FALSE;
    }
    for (UINT i = 0; i < nents; i++)
    {
        ents[i].addr = sgl->Elements[i].Address.QuadPart;
        ents[i].length = sgl->Elements[i].Length;
        ents[i].padding = 0;
    }
    return TRUE;
}

// Makes a blob resource of size bytes out of the guest pages that sgl lists: the host shows them where they are, and
// nothing is copied to it. The host may refuse, as QEMU does without a shared memory backend or for more bytes than
// its udmabuf takes: only an answer tells.
NTSTATUS VioGpuCommands::ResourceCreateBlob(UINT res_id, PSCATTER_GATHER_LIST sgl, ULONGLONG size)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_RES_CREATE_BLOB cmd = (PGPU_RES_CREATE_BLOB)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || !AddMemEntries(vbuf, sgl))
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
    cmd->resource_id = res_id;
    cmd->blob_mem = VIRTIO_GPU_BLOB_MEM_GUEST;
    cmd->blob_flags = VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE | VIRTIO_GPU_BLOB_FLAG_USE_SHAREABLE;
    cmd->nr_entries = sgl->NumberOfElements;
    cmd->size = size;

    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

// Backs a resource with the guest pages that sgl lists.
NTSTATUS VioGpuCommands::ResourceAttachBacking(UINT res_id, PSCATTER_GATHER_LIST sgl)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_ATTACH_BACKING cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_ATTACH_BACKING)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || !AddMemEntries(vbuf, sgl))
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    cmd->resource_id = res_id;
    cmd->nr_entries = sgl->NumberOfElements;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    // A refused backing would leave the resource blank: only an answer tells.
    return SendAndWait(m_pCtrl, vbuf, 0, NULL, 0);
}

PAGED_CODE_SEG_END

// With wait, fenced, and returns once the device has answered: it has let go of the pages of a blob resource then.
NTSTATUS VioGpuCommands::ResourceUnref(UINT res_id, BOOLEAN wait)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_UNREF cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_UNREF)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    cmd->resource_id = res_id;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return wait ? SendAndWait(m_pCtrl, vbuf, VIOGPU_SEND_FENCE, NULL, 0) : Send(m_pCtrl, vbuf);
}

NTSTATUS VioGpuCommands::ResourceDetachBacking(UINT res_id)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_DETACH_BACKING cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_DETACH_BACKING)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    cmd->resource_id = res_id;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    // Fenced and waited for: the backing pages may be freed only once the device answers.
    return SendAndWait(m_pCtrl, vbuf, VIOGPU_SEND_FENCE, NULL, 0);
}

PVOID VioGpuCommands::AllocCmdResp(PGPU_VBUFFER *buf, int cmd_sz, int resp_sz, u32 resp_type)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_VBUFFER vbuf;
    vbuf = m_pCtrl->AllocBuffer(cmd_sz, resp_sz, resp_type);
    *buf = vbuf;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return vbuf ? vbuf->buf : NULL;
}

PVOID VioGpuCommands::AllocCmd(PGPU_VBUFFER *buf, int sz)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (buf == NULL || sz == 0)
    {
        return NULL;
    }

    PGPU_VBUFFER vbuf = m_pCtrl->AllocBuffer(sz, sizeof(GPU_CTRL_HDR), VIRTIO_GPU_RESP_OK_NODATA);
    *buf = vbuf;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s  vbuf = %p\n", __FUNCTION__, vbuf));

    return vbuf ? vbuf->buf : NULL;
}

// Shows a resource on a scanout, or none for resource 0. With wait, returns once the device has answered: QEMU checks
// there that the resource exists, and up to QEMU 11.1, on its 2D device, that it has backing.
NTSTATUS VioGpuCommands::SetScanout(UINT scan_id, UINT res_id, UINT width, UINT height, UINT x, UINT y, BOOLEAN wait)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_SET_SCANOUT cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_SET_SCANOUT)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    cmd->resource_id = res_id;
    cmd->scanout_id = scan_id;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->r.x = x;
    cmd->r.y = y;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return wait ? SendAndWait(m_pCtrl, vbuf, 0, NULL, 0) : Send(m_pCtrl, vbuf);
}

// Shows a blob resource on a scanout, or none for resource 0: its first width x height pixels, in rows of stride bytes.
NTSTATUS VioGpuCommands::SetScanoutBlob(UINT scan_id,
                                        UINT res_id,
                                        UINT format,
                                        UINT width,
                                        UINT height,
                                        UINT stride,
                                        BOOLEAN wait,
                                        UINT offset)
{
    PGPU_VBUFFER vbuf;
    PGPU_SET_SCANOUT_BLOB cmd = (PGPU_SET_SCANOUT_BLOB)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT_BLOB;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->scanout_id = scan_id;
    cmd->resource_id = res_id;
    cmd->width = width;
    cmd->height = height;
    cmd->format = format;
    cmd->strides[0] = stride;
    cmd->offsets[0] = offset;

    return wait ? SendAndWait(m_pCtrl, vbuf, 0, NULL, 0) : Send(m_pCtrl, vbuf);
}

PAGED_CODE_SEG_BEGIN

PVOID VioGpuCommands::AllocCursor(PGPU_VBUFFER *buf)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_VBUFFER vbuf;
    vbuf = m_pCursor->AllocBuffer(sizeof(GPU_UPDATE_CURSOR), 0, 0);
    *buf = vbuf;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s  vbuf = %p\n", __FUNCTION__, vbuf));

    return vbuf ? vbuf->buf : NULL;
}

// Shows the cursor image of resource res_id on a scanout with its top left at x, y and its hot spot at hot_x, hot_y in
// the image. Resource 0 hides the cursor.
NTSTATUS VioGpuCommands::UpdateCursor(UINT scanout, UINT res_id, INT x, INT y, UINT hot_x, UINT hot_y)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_UPDATE_CURSOR crsr = (PGPU_UPDATE_CURSOR)AllocCursor(&vbuf);
    if (crsr == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(crsr, sizeof(*crsr));

    crsr->hdr.type = VIRTIO_GPU_CMD_UPDATE_CURSOR;
    crsr->pos.scanout_id = scanout;
    // Left of or above the scanout for a pointer near its edge: QEMU reads the position as signed, as it reads the
    // Linux driver's negative positions.
    crsr->pos.x = (UINT)x;
    crsr->pos.y = (UINT)y;
    crsr->resource_id = res_id;
    crsr->hot_x = hot_x;
    crsr->hot_y = hot_y;

    return Send(m_pCursor, vbuf);
}

// Moves the cursor of resource res_id on a scanout so that its top left is at x, y.
NTSTATUS VioGpuCommands::MoveCursor(UINT scanout, UINT res_id, INT x, INT y)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_UPDATE_CURSOR crsr = (PGPU_UPDATE_CURSOR)AllocCursor(&vbuf);
    if (crsr == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(crsr, sizeof(*crsr));

    crsr->hdr.type = VIRTIO_GPU_CMD_MOVE_CURSOR;
    crsr->pos.scanout_id = scanout;
    crsr->pos.x = (UINT)x;
    crsr->pos.y = (UINT)y;
    crsr->resource_id = res_id;

    return Send(m_pCursor, vbuf);
}

PAGED_CODE_SEG_END
