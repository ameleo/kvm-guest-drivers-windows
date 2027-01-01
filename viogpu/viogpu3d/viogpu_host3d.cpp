/*
 * Copyright (C) 2019-2022 Red Hat, Inc.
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

#include "helper.h"
#include "driver.h"
#include "viogpudo.h"
#include "viogpu_host3d.h"

#if !DBG
#include "viogpu_host3d.tmh"
#endif

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuHost3D::Init(_In_ VioGpuAdapter *pAdapter)
{
    PAGED_CODE();
    m_pAdapter = pAdapter;
    RtlZeroMemory(m_Infos, sizeof(m_Infos));
    m_Capsets = 0;
}

BOOLEAN VioGpuHost3D::Has3D(void) const
{
    PAGED_CODE();
    return m_pAdapter->HasFeature(VIRTIO_GPU_F_VIRGL) && m_pAdapter->HasFeature(VIRTIO_GPU_F_RESOURCE_BLOB) &&
           m_pAdapter->HasFeature(VIRTIO_GPU_F_CONTEXT_INIT);
}

void VioGpuHost3D::Open(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s virgl %d, blob %d, context init %d, %u protocols\n",
              __FUNCTION__,
              m_pAdapter->HasFeature(VIRTIO_GPU_F_VIRGL),
              m_pAdapter->HasFeature(VIRTIO_GPU_F_RESOURCE_BLOB),
              m_pAdapter->HasFeature(VIRTIO_GPU_F_CONTEXT_INIT),
              m_pAdapter->GetNumCapsets()));
    if (!m_pAdapter->HasFeature(VIRTIO_GPU_F_VIRGL))
    {
        // The host lists none.
        return;
    }

    LONG64 Capsets = 0;
    UINT Count = min(m_pAdapter->GetNumCapsets(), (UINT)VIRTIO_GPU_MAX_CAPSET_ID);
    for (UINT i = 0; i < Count; i++)
    {
        GPU_RESP_CAPSET_INFO Info = {};
        NTSTATUS Status = m_pAdapter->GetCommands()->GetCapsetInfo(i, &Info);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s protocol %u not read, status 0x%X\n", __FUNCTION__, i, Status));
            if (VioGpuCommands::NoAnswer(Status))
            {
                // Each one not answered holds up the start.
                break;
            }
            continue;
        }
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s protocol %u: id %u, version %u, %u bytes\n",
                  __FUNCTION__,
                  i,
                  Info.capset_id,
                  Info.capset_max_version,
                  Info.capset_max_size));
        if (Info.capset_id == 0 || Info.capset_id > VIRTIO_GPU_MAX_CAPSET_ID)
        {
            continue;
        }
        m_Infos[Info.capset_id].MaxVersion = Info.capset_max_version;
        m_Infos[Info.capset_id].MaxSize = Info.capset_max_size;
        Capsets |= 1LL << Info.capset_id;
    }
    InterlockedExchange64(&m_Capsets, Capsets);
}

void VioGpuHost3D::Close(void)
{
    PAGED_CODE();
    InterlockedExchange64(&m_Capsets, 0);
}

#pragma code_seg(pop)
