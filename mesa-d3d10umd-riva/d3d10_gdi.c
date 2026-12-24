/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 *
 **************************************************************************/


#include "util/u_debug.h"
#include "util/u_inlines.h"
#include "util/format/u_format.h"
#include "target-helpers/inline_debug_helper.h"
#include "llvmpipe/lp_public.h"
#include "softpipe/sp_public.h"
#include "sw/gdi/gdi_sw_winsys.h"

#include "winddk_compat.h"
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern struct pipe_screen *
d3d10_create_screen(void);

/* -------------------------------------------------------------------------
 * Direct WDDM 2.0 Scanout Bridge (RivaAdrenoWddm2.sys Escape)
 * ------------------------------------------------------------------------- */
typedef struct _RIVA_ESCAPE_PRESENT {
   UINT32 Magic;
   UINT32 Cmd;
   UINT32 Width;
   UINT32 Height;
   UINT32 Pitch;
   UINT32 Reserved;
   UINT64 UserPtr;
} RIVA_ESCAPE_PRESENT;

#define RIVA_ESCAPE_MAGIC       0x52495641U
#define RIVA_ESCAPE_CMD_PRESENT 1U

typedef NTSTATUS (APIENTRY *PFN_D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME)(D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME *);
typedef NTSTATUS (APIENTRY *PFN_D3DKMT_ESCAPE)(CONST D3DKMT_ESCAPE *);
typedef NTSTATUS (APIENTRY *PFN_D3DKMT_CLOSEADAPTER)(CONST D3DKMT_CLOSEADAPTER *);

static D3DKMT_HANDLE g_riva_adapter = 0;
static PFN_D3DKMT_ESCAPE g_pfn_escape = NULL;
static void (*g_orig_flush_frontbuffer)(struct pipe_screen *, struct pipe_context *,
                                        struct pipe_resource *, unsigned, unsigned,
                                        void *, unsigned, struct pipe_box *) = NULL;

extern void RivaUmdTrace(const char *msg);

static int
riva_ensure_kmt(void)
{
   if (g_riva_adapter && g_pfn_escape)
      return 1;

   HMODULE gdi = GetModuleHandleA("gdi32.dll");
   if (!gdi) gdi = LoadLibraryA("gdi32.dll");
   if (!gdi) {
      RivaUmdTrace("riva_ensure_kmt: no gdi32.dll");
      return 0;
   }

   PFN_D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME pOpen =
      (PFN_D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME)GetProcAddress(gdi, "D3DKMTOpenAdapterFromGdiDisplayName");
   g_pfn_escape = (PFN_D3DKMT_ESCAPE)GetProcAddress(gdi, "D3DKMTEscape");
   if (!pOpen || !g_pfn_escape) {
      RivaUmdTrace("riva_ensure_kmt: missing D3DKMT exports");
      return 0;
   }

   D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME oa;
   memset(&oa, 0, sizeof(oa));
   wcscpy(oa.DeviceName, L"\\\\.\\DISPLAY1");
   NTSTATUS st = pOpen(&oa);
   if (st != 0 || !oa.hAdapter) {
      static int s_err = 0;
      if (!s_err) {
         s_err = 1;
         char msg[96];
         _snprintf(msg, sizeof(msg), "riva_ensure_kmt: DISPLAY1 failed st=0x%08lx", (unsigned long)st);
         RivaUmdTrace(msg);
      }
      return 0;
   }

   g_riva_adapter = oa.hAdapter;
   RivaUmdTrace("riva_ensure_kmt: DISPLAY1 OK");
   return 1;
}

static void
riva_wddm_flush_frontbuffer(struct pipe_screen *screen,
                            struct pipe_context *pipe,
                            struct pipe_resource *res,
                            unsigned level, unsigned layer,
                            void *context_private,
                            unsigned nboxes,
                            struct pipe_box *sub_box)
{
   if (pipe && res && riva_ensure_kmt()) {
      const struct util_format_description *desc = util_format_description(res->format);
      if (desc && desc->block.bits == 32) {
         struct pipe_transfer *xfer = NULL;
         unsigned w = res->width0;
         unsigned h = res->height0;
         const uint8_t *map = pipe_texture_map(pipe, res, level, layer, PIPE_MAP_READ, 0, 0, w, h, &xfer);
         if (map) {
            RIVA_ESCAPE_PRESENT pkt;
            memset(&pkt, 0, sizeof(pkt));
            pkt.Magic   = RIVA_ESCAPE_MAGIC;
            pkt.Cmd     = RIVA_ESCAPE_CMD_PRESENT;
            pkt.Width   = w;
            pkt.Height  = h;
            pkt.Pitch   = xfer->stride;
            pkt.UserPtr = (UINT64)(uintptr_t)map;

            D3DKMT_ESCAPE esc;
            memset(&esc, 0, sizeof(esc));
            esc.hAdapter              = g_riva_adapter;
            esc.Type                  = D3DKMT_ESCAPE_DRIVERPRIVATE;
            esc.pPrivateDriverData    = &pkt;
            esc.PrivateDriverDataSize = sizeof(pkt);
            NTSTATUS est = g_pfn_escape(&esc);
            static int s_esc_logged = 0;
            if (!s_esc_logged) {
               s_esc_logged = 1;
               char msg[96];
               _snprintf(msg, sizeof(msg), "riva_wddm_flush_frontbuffer: Escape %ux%u st=0x%08lx",
                         w, h, (unsigned long)est);
               RivaUmdTrace(msg);
            }

            pipe_texture_unmap(pipe, xfer);
            return;
         }
      }
   }

   if (g_orig_flush_frontbuffer) {
      g_orig_flush_frontbuffer(screen, pipe, res, level, layer, context_private, nboxes, sub_box);
   }
}

static HDC
d3d10_gdi_acquire_hdc(void *winsys_drawable_handle) {
   D3DKMT_PRESENT *pPresentInfo = (D3DKMT_PRESENT *)winsys_drawable_handle;

   HWND hWnd = pPresentInfo->hWindow;
   return GetDC(hWnd);
}

static void
d3d10_gdi_release_hdc(void *winsys_drawable_handle, HDC hDC) {
   D3DKMT_PRESENT *pPresentInfo = (D3DKMT_PRESENT *)winsys_drawable_handle;

   HWND hWnd = pPresentInfo->hWindow;
   ReleaseDC(hWnd, hDC);
}

struct pipe_screen *
d3d10_create_screen(void)
{
   const char *default_driver;
   const char *driver;
   struct pipe_screen *screen = NULL;
   struct sw_winsys *winsys;

   winsys = gdi_create_sw_winsys(d3d10_gdi_acquire_hdc, d3d10_gdi_release_hdc);
   if(!winsys)
      goto no_winsys;

#ifdef GALLIUM_LLVMPIPE
   default_driver = "llvmpipe";
#else
   default_driver = "softpipe";
#endif

   driver = debug_get_option("GALLIUM_DRIVER", default_driver);

#ifdef GALLIUM_LLVMPIPE
   if (strcmp(driver, "llvmpipe") == 0) {
      screen = llvmpipe_create_screen( winsys );
   }
#else
   (void)driver;
#endif

   if (screen == NULL) {
      screen = softpipe_create_screen( winsys );
   }

   if (screen == NULL)
      goto no_screen;

   g_orig_flush_frontbuffer = screen->flush_frontbuffer;
   screen->flush_frontbuffer = riva_wddm_flush_frontbuffer;

   return debug_screen_wrap( screen );

no_screen:
   winsys->destroy(winsys);
no_winsys:
   return NULL;
}
