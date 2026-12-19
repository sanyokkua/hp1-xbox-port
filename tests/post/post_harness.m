/*
 * post_harness.m -- offline check of the picture effects (nv2a_post.m) against plain C.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Runs the real Metal passes on a BMP (a plain RECOMP_GL_DUMP frame) and, for the
 * scene effects, a synthetic depth buffer; computes the same result in C straight
 * from the formulas in docs/PORTING.md and compares. Build and run: tests/post/run.sh <bmp>
 */
#include "../../engine/xboxrecomp/src/nv2a_metal/nv2a_post.m"

volatile int nv2a_vk_scale_pct, nv2a_vk_fxaa = 1, nv2a_vk_aniso = 16, nv2a_vk_square = 1;
volatile int nv2a_mtl_fps_overlay;
volatile float recomp_hud_shown_fraction = 1.0f;
volatile uint32_t recomp_movie_draw_count;
int xbox_video_widescreen(void) { return 1; }
void xbox_vblank_nudge(long long us) { (void)us; }
long long xbox_vblank_period_us(void) { return 16667; }
long long xbox_vblank_next_us(void) { return 0; }

static id<MTLDevice> dev;
static id<MTLCommandQueue> q;
static id<MTLCommandBuffer> cb;
static id<MTLBlitCommandEncoder> cur_blit;

static id<MTLTexture> h_make(MTLPixelFormat f, uint32_t w, uint32_t h, MTLTextureUsage u)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    d.usage = u; d.storageMode = MTLStorageModeShared;
    return [dev newTextureWithDescriptor:d];
}
static void h_nop(void) {}
static void h_end_blit(void) { [cur_blit endEncoding]; cur_blit = nil; }
static id<MTLBlitCommandEncoder> h_blit(void) { if (!cur_blit) cur_blit = [cb blitCommandEncoder]; return cur_blit; }
static id<MTLCommandBuffer> h_cmd(void) { return cb; }

static uint8_t *load_bmp(const char *p, int *w, int *h)
{
    FILE *f = fopen(p, "rb"); long l; uint8_t *d;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); l = ftell(f); rewind(f); d = malloc(l); fread(d, 1, l, f); fclose(f);
    *w = *(int32_t *)(d + 18); *h = *(int32_t *)(d + 22);
    return d + *(uint32_t *)(d + 10);
}

static void begin(void) { cb = [q commandBuffer]; }
static void finish(void) { h_end_blit(); [cb commit]; [cb waitUntilCompleted]; }

static int cmp8(const char *name, const uint8_t *a, const uint8_t *b, size_t n, double allow_pct)
{
    size_t over = 0; int mx = 0;
    for (size_t i = 0; i < n; i++) { if ((i & 3) == 3) continue; int d = abs(a[i] - b[i]); if (d > mx) mx = d; if (d > 1) over++; }
    double pct = 100.0 * over / (n * 3 / 4);
    int ok = pct <= allow_pct;
    printf("%-34s max diff %d, pixels over 1 LSB %.4f%% (allow %.2f%%) %s\n", name, mx, pct, allow_pct, ok ? "PASS" : "FAIL");
    return ok;
}

/* ---- oracle helpers: bilinear sample, clamp to edge, texel centres at +0.5 ---- */
typedef struct { const float *d; int w, h, c; } Img;
static float tex_at(const Img *t, int x, int y, int ch)
{
    x = x < 0 ? 0 : x >= t->w ? t->w - 1 : x; y = y < 0 ? 0 : y >= t->h ? t->h - 1 : y;
    return t->d[((size_t)y * t->w + x) * t->c + ch];
}
static float bil(const Img *t, float u, float v, int ch)
{
    float x = u * t->w - 0.5f, y = v * t->h - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - x0, fy = y - y0;
    return (tex_at(t, x0, y0, ch) * (1 - fx) + tex_at(t, x0 + 1, y0, ch) * fx) * (1 - fy) +
           (tex_at(t, x0, y0 + 1, ch) * (1 - fx) + tex_at(t, x0 + 1, y0 + 1, ch) * fx) * fy;
}
static float q8(float v) { v = v < 0 ? 0 : v > 1 ? 1 : v; return lrintf(v * 255.0f) / 255.0f; }
static float q16(float v) { return (float)(_Float16)v; }
static float lumaf(float r, float g, float b) { return 0.299f * r + 0.587f * g + 0.114f * b; }

/* Float images from BGRA bytes: channels r,g,b in 0..1 (c = 3). */
static Img from_bgra(const uint8_t *p, int w, int h)
{
    float *d = malloc((size_t)w * h * 3 * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) { d[i*3] = p[i*4+2] / 255.0f; d[i*3+1] = p[i*4+1] / 255.0f; d[i*3+2] = p[i*4] / 255.0f; }
    return (Img){d, w, h, 3};
}

/* ---- gamma + FXAA oracle ---- */
static void oracle_grade(float *c, const float G[4])
{
    for (int k = 0; k < 3; k++) { float v = c[k] < 0 ? 0 : c[k]; c[k] = powf(v, G[0]) * G[1 + k]; }
}
static void oracle_fxaa(const Img *t, const float G[4], uint8_t *out, int fxaa)
{
    int W = t->w, H = t->h; float rx = 1.0f / W, ry = 1.0f / H;
#define SMP(u, v, ch) bil(t, (u), (v), (ch))
#define LUM(u, v) lumaf(SMP(u, v, 0), SMP(u, v, 1), SMP(u, v, 2))
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        float u = (x + 0.5f) / W, v = (y + 0.5f) / H, c[3];
        for (int k = 0; k < 3; k++) c[k] = SMP(u, v, k);
        if (fxaa) {
            float M = LUM(u, v), U = LUM(u, v - ry), D = LUM(u, v + ry), L = LUM(u - rx, v), R = LUM(u + rx, v);
            float hi = fmaxf(M, fmaxf(fmaxf(U, D), fmaxf(L, R))), lo = fminf(M, fminf(fminf(U, D), fminf(L, R))), range = hi - lo;
            if (!(range < fmaxf(0.0312f, 0.125f * hi))) {
                float UL = LUM(u - rx, v - ry), UR = LUM(u + rx, v - ry), DL = LUM(u - rx, v + ry), DR = LUM(u + rx, v + ry);
                float DU = D + U, LR = L + R, lc = DL + UL, dc = DL + DR, rc = DR + UR, uc = UR + UL;
                float eh = fabsf(lc - 2 * L) + 2 * fabsf(DU - 2 * M) + fabsf(rc - 2 * R);
                float ev = fabsf(uc - 2 * U) + 2 * fabsf(LR - 2 * M) + fabsf(dc - 2 * D);
                int hor = eh >= ev;
                float l1 = hor ? U : L, l2 = hor ? D : R, g1 = l1 - M, g2 = l2 - M;
                int first = fabsf(g1) >= fabsf(g2);
                float gs = 0.25f * fmaxf(fabsf(g1), fabsf(g2)), stp = hor ? ry : rx, avg;
                if (first) { stp = -stp; avg = 0.5f * (l1 + M); } else avg = 0.5f * (l2 + M);
                float su = u, sv = v; if (hor) sv += stp * 0.5f; else su += stp * 0.5f;
                float ax = hor ? rx : 0, ay = hor ? 0 : ry;
                float p1u = su - ax, p1v = sv - ay, p2u = su + ax, p2v = sv + ay;
                float e1 = LUM(p1u, p1v) - avg, e2 = LUM(p2u, p2v) - avg;
                int d1f = fabsf(e1) >= gs, d2f = fabsf(e2) >= gs;
                if (!d1f) { p1u -= ax; p1v -= ay; }
                if (!d2f) { p2u += ax; p2v += ay; }
                static const float Q[8] = {0, 0, 1, 1.5f, 2, 2, 4, 8};
                for (int k = 2; k <= 7 && !(d1f && d2f); k++) {
                    if (!d1f) { e1 = LUM(p1u, p1v) - avg; d1f = fabsf(e1) >= gs; }
                    if (!d2f) { e2 = LUM(p2u, p2v) - avg; d2f = fabsf(e2) >= gs; }
                    if (!d1f) { p1u -= ax * Q[k]; p1v -= ay * Q[k]; }
                    if (!d2f) { p2u += ax * Q[k]; p2v += ay * Q[k]; }
                }
                float dd1 = hor ? u - p1u : v - p1v, dd2 = hor ? p2u - u : p2v - v;
                int nf = dd1 < dd2; float dn = nf ? dd1 : dd2, en = nf ? e1 : e2, po = 0.5f - dn / (dd1 + dd2);
                if ((en < 0) == (M < avg)) po = 0;
                float la = (2 * (DU + LR) + lc + rc) / 12.0f;
                float s1 = fminf(fmaxf(fabsf(la - M) / range, 0), 1), s2 = (3 - 2 * s1) * s1 * s1;
                float fin = fmaxf(po, s2 * s2 * 0.75f);
                float au = u, av = v; if (hor) av += fin * stp; else au += fin * stp;
                for (int k = 0; k < 3; k++) c[k] = SMP(au, av, k);
            }
        }
        if (G[0] != 1.0f || G[2] != 1.0f || G[3] != 1.0f) oracle_grade(c, G);
        uint8_t *o = out + ((size_t)y * W + x) * 4;
        o[0] = lrintf(q8(c[2]) * 255); o[1] = lrintf(q8(c[1]) * 255); o[2] = lrintf(q8(c[0]) * 255); o[3] = 255;
    }
}

static int test_present(const uint8_t *bgra, int W, int H, const char *gamma, int fxaa)
{
    id<MTLTexture> src = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageShaderRead);
    id<MTLTexture> dst = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    uint8_t *got = malloc((size_t)W * H * 4), *want = malloc((size_t)W * H * 4);
    float G[4]; char name[64];
    setenv("RECOMP_GAMMA", gamma, 1); nv2a_post_reload(); nv2a_post_flip(NULL);
    memcpy(G, s_cfg.curve, sizeof G);
    nv2a_vk_fxaa = fxaa;
    [src replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:bgra bytesPerRow:W * 4];
    begin();
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = dst; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
    nv2a_post_bind_copy(e, 0);
    float uv[4] = {0, 0, 1, 1};
    [e setVertexBytes:uv length:sizeof uv atIndex:0];
    [e setFragmentTexture:src atIndex:0]; [e setFragmentSamplerState:s_host.linear atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    finish();
    [dst getBytes:got bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    Img im = from_bgra(bgra, W, H);
    oracle_fxaa(&im, G, want, fxaa);
    snprintf(name, sizeof name, "present gamma=%s fxaa=%d", gamma, fxaa);
    return cmp8(name, got, want, (size_t)W * H * 4, fxaa ? 0.05 : 0.0);
}

/* ---- scene effects ---- */
static float depth_of(int x, int y, int W, int H)
{
    float z = 0.90f + 0.09f * ((float)y / (float)H);
    if (x > W / 3 && x < W / 2 && y > H / 3 && y < H / 2) z -= 0.012f;      /* a box in front */
    if (y < H / 6) z = 1.0f;                                              /* sky */
    return z;
}

static float lin(float z, float n, float f) { return n / fmaxf(1.0f - z * (1.0f - n / f), 1e-6f); }
static float dat(const float *d, int W, int H, int x, int y)
{ x = x < 0 ? 0 : x >= W ? W - 1 : x; y = y < 0 ? 0 : y >= H ? H - 1 : y; return d[(size_t)y * W + x]; }

/* A depth plane written by a pass that outputs dz per pixel. */
static int write_depth(id<MTLTexture> depth, const float *dz, int W, int H)
{
        NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\nstruct VO{float4 p [[position]];};"
        "vertex VO v(uint i [[vertex_id]]){float2 q=float2((i&1)?1.0:0.0,(i&2)?1.0:0.0);VO o;o.p=float4(q.x*2-1,1-q.y*2,0,1);return o;}"
        "struct FO{float4 c [[color(0)]]; float d [[depth(any)]];};"
        "fragment FO f(VO in [[stage_in]], device const float* z [[buffer(0)]], constant uint2& s [[buffer(1)]]){FO o;o.c=float4(0);uint2 p=uint2(in.p.xy);o.d=z[p.y*s.x+p.x];return o;}";
        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
        if (!lib) { printf("depth writer: %s\n", err.localizedDescription.UTF8String); return 0; }
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"v"]; pd.fragmentFunction = [lib newFunctionWithName:@"f"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatR8Unorm;
        pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8; pd.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
        id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
        MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new]; dd.depthCompareFunction = MTLCompareFunctionAlways; dd.depthWriteEnabled = YES;
        id<MTLDepthStencilState> ds = [dev newDepthStencilStateWithDescriptor:dd];
        id<MTLTexture> dummy = h_make(MTLPixelFormatR8Unorm, W, H, MTLTextureUsageRenderTarget);
        begin();
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = dummy; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionDontCare;
        rp.depthAttachment.texture = depth; rp.depthAttachment.loadAction = MTLLoadActionClear; rp.depthAttachment.storeAction = MTLStoreActionStore;
        rp.stencilAttachment.texture = depth; rp.stencilAttachment.loadAction = MTLLoadActionClear; rp.stencilAttachment.storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        uint32_t sz[2] = {(uint32_t)W, (uint32_t)H};
        id<MTLBuffer> zb = [dev newBufferWithBytes:dz length:(size_t)W * H * 4 options:MTLResourceStorageModeShared];
        [e setRenderPipelineState:ps]; [e setDepthStencilState:ds];
        [e setFragmentBuffer:zb offset:0 atIndex:0]; [e setFragmentBytes:sz length:sizeof sz atIndex:1];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [e endEncoding];
        finish();
    return 1;
}

static int test_scene(const uint8_t *bgra, int W, int H, int ao, float bloomv, int debug, int use_depth_ref)
{
    char name[96]; (void)use_depth_ref;
    setenv("RECOMP_AO", ao ? "1" : "0", 1);
    snprintf(name, sizeof name, "%.2f", bloomv); setenv("RECOMP_BLOOM", name, 1);
    setenv("RECOMP_POST_DEBUG", debug ? "1" : "0", 1);
    nv2a_post_reload(); nv2a_post_flip(NULL);
    s_detect.fade = 1.0f;

    id<MTLTexture> scene = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    id<MTLTexture> depth = h_make(MTLPixelFormatDepth32Float_Stencil8, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    [scene replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:bgra bytesPerRow:W * 4];
    float *dz = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) dz[(size_t)y * W + x] = depth_of(x, y, W, H);
    if (!write_depth(depth, dz, W, H)) return 0;
    uint32_t gen = 0;
    NvPostSurf s = { NULL, scene, (uint32_t)W, (uint32_t)H, &gen };
    NvPostDepth d = { depth, (uint32_t)W, (uint32_t)H };
    begin();
    apply_scene_effects(&s, &d);
    finish();
    uint8_t *got = malloc((size_t)W * H * 4);
    [scene getBytes:got bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];

    /* ---- oracle ---- */
    Img src = from_bgra(bgra, W, H);
    int hw = W / 2, hh = H / 2, qw = W / 4, qh = H / 4;
    float n = s_cfg.near_z, f = s_cfg.far_z, F = s_cfg.fade_far, R = 1.0f;
    float *aor = calloc((size_t)hw * hh, 4), *aob = calloc((size_t)hw * hh, 4);
    static const int bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    for (size_t i = 0; i < (size_t)hw * hh; i++) aob[i] = 1.0f;
    if (ao) {
        for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) {
            int cx = (int)(((x + 0.5f) / hw) * W), cy = (int)(((y + 0.5f) / hh) * H);
            float raw = dat(dz, W, H, cx, cy), out = 1.0f;
            if (raw < 0.99999f) {
                float z = lin(raw, n, f), zl = lin(dat(dz, W, H, cx - 1, cy), n, f), zr = lin(dat(dz, W, H, cx + 1, cy), n, f);
                float zu = lin(dat(dz, W, H, cx, cy - 1), n, f), zd = lin(dat(dz, W, H, cx, cy + 1), n, f);
                float gx = fabsf(z - zl) < fabsf(zr - z) ? z - zl : zr - z, gy = fabsf(z - zu) < fabsf(zd - z) ? z - zu : zd - z;
                float rpx = fminf(fmaxf(R * H / z, 3.0f), 0.06f * H);
                if (!(z > F)) {
                    float a0 = (bayer[(y & 3) * 4 + (x & 3)] + 0.5f) / 16.0f * 6.2832f, occ = 0;
                    for (int i = 0; i < 12; i++) {
                        float t = (i + 0.5f) / 12.0f, a = a0 + i * 2.39996f;
                        float ox = cosf(a) * rpx * sqrtf(t), oy = sinf(a) * rpx * sqrtf(t);
                        int qx = cx + (int)ox, qy = cy + (int)oy;
                        float zs = lin(dat(dz, W, H, qx, qy), n, f), plane = z + ox * gx + oy * gy, diff = plane - zs;
                        float eps = 0.004f * z + 0.02f, rng = 2 * R;
                        occ += (diff >= eps ? 1.0f : 0.0f) * fminf(fmaxf(1.0f - (diff - eps) / rng, 0), 1);
                    }
                    float t = fminf(fmaxf((z - F * 0.5f) / (F * 0.5f), 0), 1), fade = 1.0f - t * t * (3 - 2 * t);
                    out = fminf(fmaxf(1.0f - 0.9f * fade * occ / 12.0f, 0), 1);
                }
            }
            aor[(size_t)y * hw + x] = q8(out);
        }
        for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) {
            float z0 = lin(dat(dz, W, H, 2 * x + 1, 2 * y + 1), n, f), acc = 0, ws = 0;
            for (int j = -2; j <= 1; j++) for (int i = -2; i <= 1; i++) {
                int qx = x + i < 0 ? 0 : x + i >= hw ? hw - 1 : x + i, qy = y + j < 0 ? 0 : y + j >= hh ? hh - 1 : y + j;
                float zq = lin(dat(dz, W, H, 2 * qx + 1, 2 * qy + 1), n, f);
                float w = fminf(fmaxf(1.0f - fabsf(zq - z0) / (0.05f * z0 + 0.1f), 0), 1);
                acc += aor[(size_t)qy * hw + qx] * w; ws += w;
            }
            aob[(size_t)y * hw + x] = q8(ws > 0 ? acc / ws : 1.0f);
        }
    }
    float *ping = calloc((size_t)qw * qh * 4, 4), *pong = calloc((size_t)qw * qh * 4, 4);
    Img pI = {ping, qw, qh, 4}, qI = {pong, qw, qh, 4};
    for (size_t i = 0; i < (size_t)qw * qh; i++) ping[i * 4 + 3] = 1;
    if (bloomv > 0) {
        for (int y = 0; y < qh; y++) for (int x = 0; x < qw; x++) {
            float acc[3] = {0, 0, 0}; float uu = (x + 0.5f) / qw, vv = (y + 0.5f) / qh;
            for (int i = 0; i < 4; i++) {
                float ou = ((i & 1) ? 0.5f : -0.5f) * (4.0f / W), ov = ((i & 2) ? 0.5f : -0.5f) * (4.0f / H);
                float c[3]; for (int k = 0; k < 3; k++) c[k] = bil(&src, uu + ou, vv + ov, k);
                float m = fmaxf(c[0], fmaxf(c[1], c[2])), mn = fminf(c[0], fminf(c[1], c[2])), sat = m > 0 ? (m - mn) / m : 0;
                float thr = 0.78f + (0.6f - 0.78f) * sat, w = fminf(fmaxf((m - thr) / (1 - thr), 0), 1);
                for (int k = 0; k < 3; k++) acc[k] += c[k] * w;
            }
            for (int k = 0; k < 3; k++) ping[((size_t)y * qw + x) * 4 + k] = q16(acc[k] * 0.25f);
        }
        static const float Wt[5] = {0.227027f, 0.1945946f, 0.1216216f, 0.054054f, 0.016216f};
        for (int pass = 0; pass < 4; pass++) {
            int m = pass / 2 + 1, horiz = pass % 2 == 0;
            Img *si = horiz ? &pI : &qI; float *dp = horiz ? pong : ping;
            for (int y = 0; y < qh; y++) for (int x = 0; x < qw; x++) {
                float uu = (x + 0.5f) / qw, vv = (y + 0.5f) / qh, sx = horiz ? (float)m / qw : 0, sy = horiz ? 0 : (float)m / qh;
                for (int k = 0; k < 3; k++) {
                    float a = bil(si, uu, vv, k) * Wt[0];
                    for (int i = 1; i <= 4; i++) a += (bil(si, uu + sx * i, vv + sy * i, k) + bil(si, uu - sx * i, vv - sy * i, k)) * Wt[i];
                    dp[((size_t)y * qw + x) * 4 + k] = q16(a);
                }
                dp[((size_t)y * qw + x) * 4 + 3] = 1;
            }
        }
    }
    Img aI = {aob, hw, hh, 1};
    uint8_t *want = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        float uu = (x + 0.5f) / W, vv = (y + 0.5f) / H, c[3], v = bil(&aI, uu, vv, 0), o[3];
        for (int k = 0; k < 3; k++) c[k] = tex_at(&src, x, y, k);
        if (debug) { o[0] = o[1] = o[2] = v; }
        else {
            float l = lumaf(c[0], c[1], c[2]), t = fminf(fmaxf((l - 0.55f) / 0.35f, 0), 1), keep = t * t * (3 - 2 * t);
            float vp = 1.0f + (v - 1.0f) * 1.0f * (1.0f - keep);
            for (int k = 0; k < 3; k++) o[k] = c[k] * vp + bil(&pI, uu, vv, k) * bloomv;
        }
        uint8_t *p = want + ((size_t)y * W + x) * 4;
        p[0] = lrintf(q8(o[2]) * 255); p[1] = lrintf(q8(o[1]) * 255); p[2] = lrintf(q8(o[0]) * 255); p[3] = bgra[((size_t)y * W + x) * 4 + 3];
    }
    snprintf(name, sizeof name, "scene ao=%d bloom=%.2f debug=%d", ao, bloomv, debug);
    return cmp8(name, got, want, (size_t)W * H * 4, 0.1);
}

/* ---- render scale rules (docs/PORTING.md): stored sizes for known title sizes ---- */
static int test_sizes(void)
{
    static const struct { uint32_t w, h; double k; int square; uint32_t pw, ph; } cases[] = {
        { 640, 480, 4.0, 1, 3413, 1920 },       /* race frame, square on */
        { 640, 480, 4.0, 0, 2560, 1920 },       /* square off */
        { 1280, 480, 4.0, 1, 3413, 1920 },      /* 2x horizontal AA */
        { 320, 240, 4.0, 1, 853, 480 },         /* blur ring at half the render scale */
        { 320, 240, 2.0, 0, 320, 240 },         /* ... not below 1x */
        { 256, 256, 4.0, 1, 341, 256 },         /* other small targets at the offscreen 1x */
        { 640, 480, 1.0, 0, 640, 480 },
        { 640, 480, 2.5, 0, 1600, 1200 },
        { 8192, 8192, 4.0, 0, 16384, 16384 },   /* per-axis size limit */
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint32_t pw, ph;
        s_resize.square_known = 1;
        s_resize.square_used = cases[i].square;
        nv2a_post_surface_dims(cases[i].w, cases[i].h, cases[i].k, 16384, &pw, &ph);
        if (pw != cases[i].pw || ph != cases[i].ph) {
            printf("size %ux%u at %gx square %d: got %ux%u, want %ux%u FAIL\n", cases[i].w, cases[i].h,
                   cases[i].k, cases[i].square, pw, ph, cases[i].pw, cases[i].ph);
            ok = 0;
        }
    }
    printf("%-34s %s\n", "surface sizes", ok ? "PASS" : "FAIL");
    return ok;
}

/* No scene effect wanted: the work textures are freed at the next flip, and no draw builds scene structs. */
static int test_work_freed(void)
{
    int had = s_work.copy != nil && s_work.glow_a != nil, active_on, ok;
    setenv("RECOMP_AO", "1", 1); setenv("RECOMP_BLOOM", "0.35", 1);
    nv2a_post_reload(); nv2a_post_flip(NULL);
    active_on = nv2a_post_scene_active();
    setenv("RECOMP_AO", "0", 1); setenv("RECOMP_BLOOM", "0", 1);
    nv2a_post_reload(); nv2a_post_flip(NULL);
    ok = had && active_on && !nv2a_post_scene_active() && !s_work.copy && !s_work.occ_raw && !s_work.occ_soft
         && !s_work.glow_a && !s_work.glow_b;
    printf("%-34s %s\n", "work textures freed, active flag", ok ? "PASS" : "FAIL");
    return ok;
}

/* ---- the old post shaders against the new ones, on the same input ----
 * The old shader source is not in the tree: run.sh writes it from git history to a scratch file and passes the path.
 * It is read here only as test input: the string literals of one function are joined into the MSL source. */
static NSString *old_msl(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *t;
    NSMutableString *out = [NSMutableString string];
    if (!f) return nil;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    t = malloc(n + 1); n = (long)fread(t, 1, n, f); t[n] = 0; fclose(f);
    char *p = strstr(t, "post_msl(void)");
    if (!p || !(p = strstr(p, "return"))) { free(t); return nil; }
    for (p += 6; *p && *p != ';'; p++) {
        if (p[0] == '/' && p[1] == '*') { p = strstr(p, "*/"); if (!p) break; p++; continue; }
        if (*p != '"') continue;
        for (p++; *p && *p != '"'; p++) {
            char c = *p;
            if (c == '\\' && p[1]) { p++; c = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p; }
            [out appendFormat:@"%c", c];
        }
    }
    free(t);
    return out.length ? out : nil;
}

static struct { id<MTLRenderPipelineState> present, fxaa, ao, aoblur, bright, blur, comp; } O;

static int old_init(const char *path)
{
    NSString *src = old_msl(path);
    NSError *err = nil;
    id<MTLLibrary> lib = src ? [dev newLibraryWithSource:src options:s_host.copts error:&err] : nil;
    const struct { const char *fs; MTLPixelFormat fmt; id<MTLRenderPipelineState> __strong *out; } P[] = {
        { "present_fs", MTLPixelFormatBGRA8Unorm, &O.present }, { "fxaa_fs", MTLPixelFormatBGRA8Unorm, &O.fxaa },
        { "ao_fs", MTLPixelFormatR8Unorm, &O.ao }, { "aoblur_fs", MTLPixelFormatR8Unorm, &O.aoblur },
        { "bright_fs", MTLPixelFormatRGBA16Float, &O.bright }, { "blur_fs", MTLPixelFormatRGBA16Float, &O.blur },
        { "comp_fs", MTLPixelFormatBGRA8Unorm, &O.comp } };
    if (!lib) { printf("old shaders: %s\n", err ? err.localizedDescription.UTF8String : "source not found"); return 0; }
    for (size_t i = 0; i < sizeof P / sizeof P[0]; i++) {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"post_vs"];
        d.fragmentFunction = [lib newFunctionWithName:@(P[i].fs)];
        d.colorAttachments[0].pixelFormat = P[i].fmt;
        if (!(*P[i].out = [dev newRenderPipelineStateWithDescriptor:d error:&err])) {
            printf("old pipeline %s: %s\n", P[i].fs, err.localizedDescription.UTF8String);
            return 0;
        }
    }
    return 1;
}

/* One full-screen pass of the old chain into dst. */
static void old_pass(id<MTLTexture> dst, id<MTLRenderPipelineState> pipe, id<MTLTexture> t0, id<MTLTexture> t1,
                     id<MTLTexture> t2, const void *b0, size_t n0, const void *b1, size_t n1, int clear)
{
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    float uv[4] = { 0, 0, 1, 1 };
    id<MTLTexture> t[3] = { t0, t1, t2 };
    rp.colorAttachments[0].texture = dst;
    rp.colorAttachments[0].loadAction = clear ? MTLLoadActionClear : MTLLoadActionDontCare;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(clear == 2 ? 0 : 1, clear == 2 ? 0 : 1, clear == 2 ? 0 : 1, 1);
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
    if (pipe) {
        [e setRenderPipelineState:pipe];
        [e setVertexBytes:uv length:sizeof uv atIndex:0];
        for (int i = 0; i < 3; i++) if (t[i]) [e setFragmentTexture:t[i] atIndex:i];
        [e setFragmentSamplerState:s_host.linear atIndex:0];
        if (b0) [e setFragmentBytes:b0 length:n0 atIndex:0];
        if (b1) [e setFragmentBytes:b1 length:n1 atIndex:1];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    }
    [e endEncoding];
}

/* The old present pass over the same source as test_present: bytes of dst, BGRA. */
static int test_old_present(const uint8_t *bgra, int W, int H, const char *gamma, int fxaa)
{
    id<MTLTexture> src = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageShaderRead);
    id<MTLTexture> a = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    id<MTLTexture> b = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    uint8_t *got = malloc((size_t)W * H * 4), *old = malloc((size_t)W * H * 4);
    float G[4]; char name[96];
    setenv("RECOMP_GAMMA", gamma, 1); nv2a_post_reload(); nv2a_post_flip(NULL);
    memcpy(G, s_cfg.curve, sizeof G);
    nv2a_vk_fxaa = fxaa;
    [src replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:bgra bytesPerRow:W * 4];
    begin();
    {   /* new */
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        float uv[4] = {0, 0, 1, 1};
        rp.colorAttachments[0].texture = a; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        nv2a_post_bind_copy(e, 0);
        [e setVertexBytes:uv length:sizeof uv atIndex:0];
        [e setFragmentTexture:src atIndex:0]; [e setFragmentSamplerState:s_host.linear atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [e endEncoding];
    }
    old_pass(b, fxaa ? O.fxaa : O.present, src, nil, nil, G, sizeof G, NULL, 0, 1);
    finish();
    [a getBytes:got bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    [b getBytes:old bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    snprintf(name, sizeof name, "old vs new present gamma=%s fxaa=%d", gamma, fxaa);
    return cmp8(name, got, old, (size_t)W * H * 4, fxaa ? 0.05 : 0.0);
}

/* The old scene chain (its own source, its own passes) against apply_scene_effects on the same scene and depth. */
static int test_old_scene(const uint8_t *bgra, int W, int H, int ao, float bloomv, int debug)
{
    char name[96];
    setenv("RECOMP_AO", ao ? "1" : "0", 1);
    snprintf(name, sizeof name, "%.2f", bloomv); setenv("RECOMP_BLOOM", name, 1);
    setenv("RECOMP_POST_DEBUG", debug ? "1" : "0", 1);
    nv2a_post_reload(); nv2a_post_flip(NULL);
    s_detect.fade = 1.0f;

    id<MTLTexture> sceneN = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    id<MTLTexture> sceneO = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    id<MTLTexture> depth = h_make(MTLPixelFormatDepth32Float_Stencil8, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    float *dz = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) dz[(size_t)y * W + x] = depth_of(x, y, W, H);
    [sceneN replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:bgra bytesPerRow:W * 4];
    [sceneO replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:bgra bytesPerRow:W * 4];
    if (!write_depth(depth, dz, W, H)) return 0;

    uint32_t gen = 0;
    NvPostSurf s = { NULL, sceneN, (uint32_t)W, (uint32_t)H, &gen };
    NvPostDepth d = { depth, (uint32_t)W, (uint32_t)H };
    begin();
    apply_scene_effects(&s, &d);
    finish();

    /* the old chain: the same passes as the old run, parameters from the same settings */
    struct { float near_, far_, w, h, strength, radius, debug, bloom, fade_m, k; } p = {
        s_cfg.near_z, s_cfg.far_z, (float)W, (float)H, ao ? 0.9f : 0.0f, 1.0f, debug ? 1.0f : 0.0f, s_cfg.bloom, s_cfg.fade_far, 1.0f };
    id<MTLTexture> src = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    id<MTLTexture> t_ao = h_make(MTLPixelFormatR8Unorm, W / 2, H / 2, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    id<MTLTexture> t_ao2 = h_make(MTLPixelFormatR8Unorm, W / 2, H / 2, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    id<MTLTexture> b0 = h_make(MTLPixelFormatRGBA16Float, W / 4, H / 4, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    id<MTLTexture> b1 = h_make(MTLPixelFormatRGBA16Float, W / 4, H / 4, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    begin();
    [h_blit() copyFromTexture:sceneO toTexture:src];
    h_end_blit();
    if (ao) {
        old_pass(t_ao, O.ao, depth, nil, nil, &p, sizeof p, NULL, 0, 0);
        old_pass(t_ao2, O.aoblur, t_ao, depth, nil, &p, sizeof p, NULL, 0, 0);
    } else {
        old_pass(t_ao2, nil, nil, nil, nil, NULL, 0, NULL, 0, 1);
    }
    if (p.bloom > 0) {
        float r[4] = { 4.0f / W, 4.0f / H, 0, 0 };
        old_pass(b0, O.bright, src, nil, nil, NULL, 0, r, sizeof r, 0);
        for (int k = 1; k <= 2; k++) {
            float hh[4] = { (float)k / (W / 4), 0, 0, 0 }, vv[4] = { 0, (float)k / (H / 4), 0, 0 };
            old_pass(b1, O.blur, b0, nil, nil, NULL, 0, hh, sizeof hh, 0);
            old_pass(b0, O.blur, b1, nil, nil, NULL, 0, vv, sizeof vv, 0);
        }
    } else {
        old_pass(b0, nil, nil, nil, nil, NULL, 0, NULL, 0, 2);
    }
    old_pass(sceneO, O.comp, src, t_ao2, b0, &p, sizeof p, NULL, 0, 0);
    finish();

    uint8_t *got = malloc((size_t)W * H * 4), *old = malloc((size_t)W * H * 4);
    [sceneN getBytes:got bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    [sceneO getBytes:old bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    snprintf(name, sizeof name, "old vs new scene ao=%d bloom=%.2f dbg=%d", ao, bloomv, debug);
    return cmp8(name, got, old, (size_t)W * H * 4, 0.1);
}

/* ---- a library that does not compile: the effects stay off, the present stays the plain copy ---- */
static int test_broken_library(const uint8_t *bgra, int W, int H)
{
    id<MTLTexture> src = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageShaderRead);
    id<MTLTexture> dst = h_make(MTLPixelFormatBGRA8Unorm, W, H, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    uint8_t *got = malloc((size_t)W * H * 4);
    int ok = 1;
    NSError *err = nil;
    MTLCompileOptions *bad = [MTLCompileOptions new];
    bad.fastMathEnabled = NO;
    bad.preprocessorMacros = @{ @"fragment": @"fragment garbage(" };      /* every fragment function becomes a syntax error */
    NvPostHost host = { dev, bad, s_host.linear, h_make, h_nop, h_end_blit, h_blit, h_cmd };
    memset(&s_pipe, 0, sizeof s_pipe);
    setenv("RECOMP_GAMMA", "warm", 1); setenv("RECOMP_AO", "1", 1); setenv("RECOMP_BLOOM", "0.5", 1);
    nv2a_vk_fxaa = 1;
    nv2a_post_init(&host);                                  /* logs "post shaders: ..." */
    ok &= !s_pipe.present_ok && !s_pipe.scene_ok && !s_pipe.grade && !s_pipe.edges;
    ok &= !nv2a_post_fxaa_on() && !nv2a_post_scene_active();

    /* plain copy pipeline of the renderer, standing in for the one the present sets before bind_copy */
    NSString *csrc = @"#include <metal_stdlib>\nusing namespace metal;\nstruct O{float4 p [[position]]; float2 uv;};"
        "vertex O cv(uint i [[vertex_id]], constant float4& r [[buffer(0)]]){float2 q=float2((i&1)?1.0:0.0,(i&2)?1.0:0.0);O o;"
        "o.p=float4(q.x*2-1,1-q.y*2,0,1);o.uv=mix(r.xy,r.zw,q);return o;}"
        "fragment float4 cf(O in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]){return t.sample(s,in.uv);}";
    id<MTLLibrary> lib = [dev newLibraryWithSource:csrc options:nil error:&err];
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"cv"]; pd.fragmentFunction = [lib newFunctionWithName:@"cf"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    id<MTLRenderPipelineState> plain = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
    if (!plain) { printf("plain copy: %s\n", err.localizedDescription.UTF8String); return 0; }

    [src replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 withBytes:bgra bytesPerRow:W * 4];
    begin();
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    float uv[4] = {0, 0, 1, 1};
    rp.colorAttachments[0].texture = dst; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
    [e setRenderPipelineState:plain];
    nv2a_post_bind_copy(e, 1);                              /* even forced FXAA must leave the plain copy set */
    [e setVertexBytes:uv length:sizeof uv atIndex:0];
    [e setFragmentTexture:src atIndex:0]; [e setFragmentSamplerState:s_host.linear atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    finish();
    [dst getBytes:got bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    ok &= memcmp(got, bgra, (size_t)W * H * 4) == 0;
    nv2a_post_flip(NULL);                                   /* a flip with nothing built must not crash */
    printf("%-34s %s\n", "broken library: effects off, plain copy", ok ? "PASS" : "FAIL");
    return ok;
}

int main(int argc, char **argv)
{
    int W, H, ok = 1;
    @autoreleasepool {
        if (argc < 2) { fprintf(stderr, "usage: post_harness <plain dump .bmp> [old post source]\n"); return 2; }
        uint8_t *bmp = load_bmp(argv[1], &W, &H);
        if (!bmp) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
        /* a 2048 x 1024 window, rows and columns multiples of 8 */
        int w = W < 2048 ? W & ~7 : 2048, h = H < 1024 ? H & ~7 : 1024;
        uint8_t *crop = malloc((size_t)w * h * 4);
        for (int y = 0; y < h; y++) memcpy(crop + (size_t)y * w * 4, bmp + (size_t)y * W * 4, (size_t)w * 4);
        dev = MTLCreateSystemDefaultDevice(); q = [dev newCommandQueue];
        MTLCompileOptions *co = [MTLCompileOptions new]; co.fastMathEnabled = NO;
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear; sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
        NvPostHost host = { dev, co, [dev newSamplerStateWithDescriptor:sd], h_make, h_nop, h_end_blit, h_blit, h_cmd };
        nv2a_post_init(&host);
        printf("input %s %dx%d, window %dx%d\n", argv[1], W, H, w, h);
        ok &= test_present(crop, w, h, "modern", 0);
        ok &= test_present(crop, w, h, "warm", 0);
        ok &= test_present(crop, w, h, "original", 1);
        ok &= test_present(crop, w, h, "modern", 1);
        ok &= test_present(crop, w, h, "warm", 1);
        ok &= test_scene(crop, w, h, 0, 0.35f, 0, 0);
        ok &= test_scene(crop, w, h, 1, 0.35f, 0, 0);
        ok &= test_scene(crop, w, h, 1, 0.0f, 0, 0);
        ok &= test_scene(crop, w, h, 1, 0.35f, 1, 0);
        ok &= test_scene(crop, w, h, 0, 1.0f, 0, 0);
        ok &= test_sizes();
        ok &= test_work_freed();
        if (argc > 2 && old_init(argv[2])) {
            ok &= test_old_present(crop, w, h, "modern", 0);
            ok &= test_old_present(crop, w, h, "warm", 0);
            ok &= test_old_present(crop, w, h, "original", 1);
            ok &= test_old_present(crop, w, h, "warm", 1);
            ok &= test_old_scene(crop, w, h, 0, 0.35f, 0);
            ok &= test_old_scene(crop, w, h, 1, 0.35f, 0);
            ok &= test_old_scene(crop, w, h, 1, 0.0f, 0);
            ok &= test_old_scene(crop, w, h, 1, 0.35f, 1);
            ok &= test_old_scene(crop, w, h, 0, 1.0f, 0);
        } else {
            puts("old vs new shaders                 SKIPPED (no old source given)");
        }
        ok &= test_broken_library(crop, w, h);
    }
    puts(ok ? "ALL PASS" : "SOME FAILED");
    return ok ? 0 : 1;
}
