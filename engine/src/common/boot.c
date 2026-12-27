/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * boot.c -- the shared boot of a game of this repo: load default.xbe, bring up the runtime, run the lifted entry
 * point. The order follows the new-game template of sp00nz's xboxrecomp (MIT, (c) sp00nz; not kept here).
 * On macOS mac_main.c owns main() and runs the game's game_main() on the game thread; game_main() calls recomp_boot(). */
#include "common/boot.h"
#include "common/game_api.h"

#include <execinfo.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL.h>
#include <xbox/xboxrecomp.h>
#include "nv2a_metal/mtl_renderer.h"

extern ptrdiff_t g_xbox_mem_offset;
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern MCPXAPUState *g_apu_state;
extern void xbe_entry_point(void);
int recomp_dispatch_init(void);
void xbox_guest_pin(int interrupt);
void xbox_OhciInit(void);              /* usb/ohci.h */
void xbox_gil_mark_main(void);
void xbox_gil_enter(void);
void xbox_gil_leave(void);

/* ---- diagnostics --------------------------------------------------------------------------------------------- */

static void dump_guest_state(void)
{
    fprintf(stderr, "  guest: eax=%08X ecx=%08X edx=%08X ebx=%08X\n         esi=%08X edi=%08X esp=%08X\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_esp);
    if (g_fs_base) {        /* the thread's TIB/KPCR: fs:[0x28] is its current thread */
        const uint8_t *m = (const uint8_t *)(uintptr_t)g_xbox_mem_offset;
#define FS32(o) (*(const uint32_t *)(m + g_fs_base + (o)))
        fprintf(stderr, "  fs base %08X: [fs:0] %08X  [fs:4] %08X  [fs:0x20] %08X  [fs:0x28] %08X\n", g_fs_base,
                FS32(0), FS32(4), FS32(0x20), FS32(0x28));
#undef FS32
    }
    if (g_esp >= XBOX_STACK_BASE && g_esp < XBOX_STACK_BASE + XBOX_STACK_SIZE) {
        const uint32_t *sp = (const uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp);
        uint32_t words = (XBOX_STACK_BASE + XBOX_STACK_SIZE - g_esp) / 4;
        int shown = 0;
        fprintf(stderr, "  guest stack (return addresses, innermost first):\n");
        for (uint32_t i = 0; i < words && i < 512 && shown < 24; i++)
            if (sp[i] > g_xbox_code_lo && sp[i] < g_xbox_code_hi) {
                fprintf(stderr, "    [esp+%u] 0x%08X\n", i * 4, sp[i]);
                shown++;
            }
    }
    fprintf(stderr, "  recent ICALL targets:");
    for (unsigned k = 0; k < 16; k++)
        fprintf(stderr, " %08X", g_icall_trace[(g_icall_trace_idx + k) & 15]);
    fprintf(stderr, "\n");
}

static void on_crash(int sig, siginfo_t *info, void *ctx)
{
    void *frames[32];
    (void)ctx;
    fprintf(stderr, "[CRASH] signal %d, fault addr %p (guest VA 0x%08X)\n", sig, info->si_addr,
            (uint32_t)((uintptr_t)info->si_addr - (uintptr_t)g_xbox_mem_offset));
    dump_guest_state();
    fprintf(stderr, "  host backtrace:\n");
    backtrace_symbols_fd(frames, backtrace(frames, 32), 2);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_crash_reporter(void)
{
    static char altstack[64 * 1024];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack };
    struct sigaction sa;
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

/* ---- boot ---------------------------------------------------------------------------------------------------- */

void recomp_error_box(const char *msg)
{
    const char *quiet = getenv("RECOMP_NO_DIALOG");
    if (!(quiet && *quiet == '1'))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, game_title(), msg, NULL);
}

static int fatal(const char *msg)
{
    fprintf(stderr, "[FATAL] %s\n", msg);
    recomp_error_box(msg);
    return 1;
}

static void *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    void *data;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = n > 0 ? malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return data;
}

static uint32_t apu_read(void *apu, uint32_t offset, unsigned size)
{
    return (uint32_t)mcpx_apu_mmio_read(apu, offset, size);
}

static void apu_write(void *apu, uint32_t offset, uint32_t value, unsigned size)
{
    mcpx_apu_mmio_write(apu, offset, value, size);
}

/* The title's audio needs the emulated APU. With AC97 "plain" its registers are plain memory ranges that the
 * runtime routes to the model through xbox_MmioRegister. RECOMP_APU=0 turns it off (plain mode only). */
static void start_apu(void)
{
    const char *ac97 = getenv("RECOMP_AC97_READY"), *apu = getenv("RECOMP_APU");
    int plain;
    if (!ac97)
        return;
    plain = !strcmp(ac97, "plain");
    if (plain && apu && !strcmp(apu, "0"))
        return;
    g_apu_state = mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
    fprintf(stderr, g_apu_state ? "[BOOT] emulated APU up\n" : "[BOOT] emulated APU FAILED to initialise\n");
    if (g_apu_state && plain)
        xbox_MmioRegister(0xFE800000, 0xFE880000, apu_read, apu_write, g_apu_state);
}

static void install_renderer(void)
{
    const char *gl = getenv("RECOMP_GL");
    if (gl && !strcmp(gl, "0"))
        return;
    nv2a_mtl_install();
}

const char *game_dir(void)
{
    const char *d = getenv("RECOMP_GAME_DIR");
    return d && *d ? d : "game";
}

/* The XBE header's entry point, for the log only (the lifted entry is xbe_entry_point()): XORed with the retail key,
 * or with the debug key when that lands inside the image. */
static uint32_t xbe_entry(const uint8_t *xbe, size_t size)
{
    uint32_t e = 0, base = 0, image = 0;
    if (size < 0x12C)
        return 0;
    memcpy(&base, xbe + 0x104, 4);
    memcpy(&image, xbe + 0x10C, 4);
    memcpy(&e, xbe + 0x128, 4);
    if ((e ^ 0xA8FC57ABu) - base < image)
        return e ^ 0xA8FC57ABu;
    return e ^ 0x94859D4Bu;
}

int recomp_boot(const char *banner, void (*game_init)(void))
{
    static const char *const defaults[][2] = {
        { "RECOMP_VBLANK", "1" }, { "RECOMP_AC97_READY", "plain" }, { "RECOMP_USB", "1" }, { "RECOMP_PB_EXEC", "1" },
        { "RECOMP_EXT_VMA", "1" },   /* guest address space above physical RAM, always on for this game */
    };
    const char *dir = game_dir();
    char path[1024];
    size_t size = 0;
    void *xbe;

    xbox_guest_pin(0);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    printf("=== %s - static recompilation ===\n", banner);
    install_crash_reporter();
    if (getenv("RECOMP_EXIT_TRACE"))
        atexit(dump_guest_state);
    for (size_t i = 0; i < sizeof defaults / sizeof defaults[0]; i++)
        setenv(defaults[i][0], defaults[i][1], 0);

    snprintf(path, sizeof path, "%s/default.xbe", dir);
    xbe = read_file(path, &size);
    if (!xbe) {
        fprintf(stderr, "cannot read %s\n", path);
        return fatal("Failed to load default.xbe. Put the extracted disc in the game directory "
                     "(or set RECOMP_GAME_DIR).");
    }
    printf("XBE %s: %zu bytes\n", path, size);
    if (!xbox_MemoryLayoutInit(xbe, size)) {
        free(xbe);
        return fatal("Failed to initialise the Xbox memory layout (the guest address range may be unavailable).");
    }
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    printf("Xbox memory mapped at host offset 0x%llX\n", (unsigned long long)g_xbox_mem_offset);

    start_apu();
    xbox_OhciInit();
    install_renderer();
    xbox_kernel_init();
    if (game_init)
        game_init();
    xbox_path_init(dir, NULL);
    xbox_kernel_bridge_init();
    g_esp = XBOX_STACK_TOP;
    if (!recomp_dispatch_init())
        fprintf(stderr, "[BOOT] flat dispatch unavailable; indirect calls will use the binary search\n");
    xbox_WatchdogStart();

    printf("Starting the guest: entry 0x%08X, esp 0x%08X\n", xbe_entry(xbe, size), g_esp);
    xbox_gil_mark_main();
    xbox_gil_enter();                /* guest code runs only under the guest lock */
    xbe_entry_point();
    xbox_gil_leave();

    /* A game normally ends through the host's quit, not here. */
    printf("The guest's entry point returned\n");
    xbox_kernel_shutdown();
    xbox_MemoryLayoutShutdown();
    free(xbe);
    return 0;
}
