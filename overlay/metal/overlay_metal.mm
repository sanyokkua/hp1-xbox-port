// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// The Metal backend: draws the menu on the drawable after the game's frame is in it, before present.
// A closed menu costs one cheap check. <PREFIX>_OVERLAY_SHOT needs a drawable that is not framebufferOnly
// (CAMetalLayer.framebufferOnly = NO).
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <cstdio>
#include <string>

#include "imgui.h"
#include "imgui_impl_metal.h"

#include "../core/overlay_core.h"

namespace {

bool g_ready = false, g_failed = false;

bool ensure_ready(id<MTLDevice> device) {
  if (g_ready) return true;
  if (g_failed) return false;
  if (!ov::imgui_draw_init() || !ImGui_ImplMetal_Init(device)) {
    std::fprintf(stderr, "[overlay] could not start the Metal backend; the menu is off\n");
    g_failed = true;
    return false;
  }
  g_ready = true;
  return true;
}

// The menu, or the game's line while it is closed.
void draw_menu_on(id<MTLCommandBuffer> cb, id<MTLTexture> tex) {
  MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = tex;
  pass.colorAttachments[0].loadAction = MTLLoadActionLoad;       // on top of the game's picture
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  ImGui_ImplMetal_NewFrame(pass);
  ov::Draw &draw = ov::imgui_draw_begin((float)tex.width, (float)tex.height);
  if (ov::core().open) ov::draw_menu(draw, (float)tex.width, (float)tex.height);
  else ov::draw_note(draw, (float)tex.width, (float)tex.height, ov::core_now_ms());
  ImDrawData *data = (ImDrawData *)ov::imgui_draw_end();
  id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
  ImGui_ImplMetal_RenderDrawData(data, cb, enc);
  [enc endEncoding];
}

// Copy the frame into a buffer and write it as a BMP when the GPU is done with it.
void shot(id<MTLCommandBuffer> cb, id<MTLTexture> tex, const std::string &path) {
  if (tex.framebufferOnly) {
    std::fprintf(stderr, "[overlay] no shot: the drawable is framebufferOnly\n");
    return;
  }
  NSUInteger w = tex.width, h = tex.height, row = w * 4;
  id<MTLBuffer> buffer = [tex.device newBufferWithLength:row * h options:MTLResourceStorageModeShared];
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(w, h, 1) toBuffer:buffer destinationOffset:0
 destinationBytesPerRow:row destinationBytesPerImage:row * h];
  [blit endEncoding];
  bool rgba = tex.pixelFormat == MTLPixelFormatRGBA8Unorm || tex.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB;
  // by value: the handler runs after the caller's string is gone
  std::string file = path;
  [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
    bool ok = ov::write_bmp(file.c_str(), (int)w, (int)h, (const uint8_t *)buffer.contents, rgba);
    std::fprintf(stderr, "[overlay] shot %s %s\n", file.c_str(), ok ? "written" : "FAILED");
  }];
}

}  // namespace

extern "C" void overlay_warm_metal(void *queue, unsigned long pixel_format) {
  @autoreleasepool {
    id<MTLCommandQueue> q = (__bridge id<MTLCommandQueue>)queue;
    if (!ensure_ready(q.device)) return;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(MTLPixelFormat)pixel_format width:64 height:64 mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModePrivate;
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = [q.device newTextureWithDescriptor:d];
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    ImGui_ImplMetal_NewFrame(pass);
    ov::imgui_draw_begin(64, 64);
    ImGui::GetForegroundDrawList()->AddText(ImVec2(1, 1), IM_COL32_WHITE, "A");
    ImDrawData *data = (ImDrawData *)ov::imgui_draw_end();
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    ImGui_ImplMetal_RenderDrawData(data, cb, enc);
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
  }
}

extern "C" void overlay_present_metal(void *command_buffer, void *texture) {
  @autoreleasepool {
    ov::drain(ov::core_now_ms());
    std::string path;
    bool want_shot = ov::take_shot(path);
    std::string note;
    bool draw = ov::core().open || ov::note_shown(ov::core_now_ms(), note);
    if (!draw && !want_shot) return;
    id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)command_buffer;
    id<MTLTexture> tex = (__bridge id<MTLTexture>)texture;
    if (draw && ensure_ready(tex.device)) draw_menu_on(cb, tex);
    if (want_shot) shot(cb, tex, path);
  }
}
