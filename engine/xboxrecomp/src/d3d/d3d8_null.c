// SPDX-License-Identifier: MIT
/*
 * The D3D8 entry points of d3d8_xbox.h, answering "no object". There is no
 * HLE renderer: titles draw through the NV2A pushbuffer executor. This file
 * also gives the xbox_d3d8 library its one source.
 */
#include <stddef.h>
#include "d3d8_xbox.h"

IDirect3D8 *xbox_Direct3DCreate8(UINT SDKVersion)
{
    (void)SDKVersion;
    return NULL;
}

IDirect3DDevice8 *xbox_GetD3DDevice(void)
{
    return NULL;
}
