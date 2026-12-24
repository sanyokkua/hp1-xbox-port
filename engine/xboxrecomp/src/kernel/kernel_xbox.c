/*
 * kernel_xbox.c - Xbox Identity & Hardware Stubs
 *
 * Provides Xbox-specific exported data (hardware info, kernel version,
 * keys, image filename) and section loading stubs.
 *
 * Most Xbox-specific hardware data is stubbed with plausible retail
 * values. Crypto keys are zeroed since we don't need Xbox Live or
 * EEPROM-based encryption on PC.
 */

#include "kernel.h"
#include "frame_shape.h"
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>

/* ============================================================================
 * Exported Data Objects
 *
 * These are global variables exported by the Xbox kernel at known ordinals.
 * Game code accesses them directly via the thunk table.
 * ============================================================================ */

/* Hardware info - default report is a standard retail Xbox.
 * A target may override via xbox_kernel_set_version() or by patching the
 * global directly; no title-specific values are baked in. */
XBOX_HARDWARE_INFO xbox_HardwareInfo = {
    .Flags       = 0x00000020,  /* Retail Xbox */
    .GpuRevision = 0xD2,       /* NV2A D2 revision */
    .McpRevision = 0xD4,       /* MCPX D4 revision */
    .Reserved    = {0, 0}
};

/* Kernel version - default is a stock retail value. Titles built against a
 * different XDK can report their own through xbox_kernel_set_version(). */
XBOX_KRNL_VERSION xbox_KrnlVersion = {
    .Major = 1,
    .Minor = 0,
    .Build = 5849,
    .Qfe   = 1
};

/* Override the kernel version reported to game code (ordinal 324).
 * Match the XDK revision the target title was built with if it checks it. */
void xbox_kernel_set_version(USHORT major, USHORT minor, USHORT build, USHORT qfe)
{
    xbox_KrnlVersion.Major = major;
    xbox_KrnlVersion.Minor = minor;
    xbox_KrnlVersion.Build = build;
    xbox_KrnlVersion.Qfe   = qfe;
}

/* Crypto keys - zeroed, not needed for PC operation.
 * These are unique per-console on real hardware. */
UCHAR xbox_EEPROMKey[16]              = {0};
UCHAR xbox_HDKey[16]                  = {0};
UCHAR xbox_SignatureKey[16]           = {0};
UCHAR xbox_LANKey[16]                 = {0};
UCHAR xbox_AlternateSignatureKeys[16][16] = {{0}};

/* Public key data for Xbox Live signature verification - not needed */
UCHAR xbox_XePublicKeyData[284] = {0};

/* Image filename - the XBE path as seen by the kernel */
static char g_image_filename[] = "\\Device\\CdRom0\\default.xbe";
XBOX_ANSI_STRING xbox_XeImageFileName = {
    .Length        = sizeof(g_image_filename) - 1,
    .MaximumLength = sizeof(g_image_filename),
    .Buffer        = g_image_filename
};

/* Launch data page - used for title-to-title launches (e.g., Xbox Dashboard → game).
 * Allocated dynamically and zeroed for normal game boot. */
static XBOX_LAUNCH_DATA_PAGE g_launch_data_page = {0};
XBOX_LAUNCH_DATA_PAGE* xbox_LaunchDataPage = &g_launch_data_page;

/* ============================================================================
 * Section Loading
 *
 * XeLoadSection/XeUnloadSection manage on-demand loading of XBE sections.
 * On Xbox, some sections are demand-paged from disc. In our recompilation,
 * the entire executable is loaded into memory, so these are reference-counting
 * no-ops.
 * ============================================================================ */

NTSTATUS __stdcall xbox_XeLoadSection(PXBE_SECTION_HEADER Section)
{
    if (!Section)
        return STATUS_INVALID_PARAMETER;

    InterlockedIncrement(&Section->SectionReferenceCount);

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_XBOX,
        "XeLoadSection: '%s' at %p (size=%u, refcount=%d)",
        Section->SectionName ? Section->SectionName : "<null>",
        Section->VirtualAddress, Section->VirtualSize,
        Section->SectionReferenceCount);

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_XeUnloadSection(PXBE_SECTION_HEADER Section)
{
    if (!Section)
        return STATUS_INVALID_PARAMETER;

    LONG new_count = InterlockedDecrement(&Section->SectionReferenceCount);

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_XBOX,
        "XeUnloadSection: '%s' (refcount=%d)",
        Section->SectionName ? Section->SectionName : "<null>",
        new_count);

    return STATUS_SUCCESS;
}

/* ============================================================================
 * EEPROM / Non-Volatile Settings
 *
 * ExQueryNonVolatileSetting / ExSaveNonVolatileSetting read and write EEPROM
 * settings. On real hardware these are stored in the 256-byte EEPROM on the
 * SMBus. For recompilation, we return sensible defaults:
 *   - Region: North America
 *   - Video: NTSC, widescreen unless RECOMP_WIDESCREEN=0
 *   - Language: English
 *   - Audio: Stereo, Dolby Digital
 *   - DVD Region: Region 1 (North America)
 * ============================================================================ */

/* Widescreen output: on unless RECOMP_WIDESCREEN starts with '0'. Read once. */
int xbox_video_widescreen(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("RECOMP_WIDESCREEN");
        on = !(v && *v == '0');
    }
    return on;
}

/* The shape of the picture (width / height), limited to 4:3 .. 16:9: RECOMP_ASPECT at start (default 16:9; the Mac
 * host sets it from the Picture row), then whatever xbox_video_set_aspect gives (the Picture row while the game runs).
 * Always 4:3 when widescreen is off. The widescreen flag itself, which the title's D3D device is created with, stays as
 * it was at boot; the title draws the same picture with it on or off (shots, 2026-12-15). */
static _Atomic double s_aspect;   /* 0: not read yet */

static double aspect_in_range(double want)
{
    return !xbox_video_widescreen() ? 4.0 / 3.0
         : !(want > 0.0) ? 16.0 / 9.0
         : want < 4.0 / 3.0 ? 4.0 / 3.0 : want > 16.0 / 9.0 ? 16.0 / 9.0 : want;
}

double xbox_video_aspect(void)
{
    double a = atomic_load(&s_aspect);
    if (a == 0.0) {
        const char *v = getenv("RECOMP_ASPECT");
        double first = aspect_in_range(v ? strtod(v, NULL) : 0.0);
        if (atomic_compare_exchange_strong(&s_aspect, &a, first))   /* else a holds what was set meanwhile */
            a = first;
    }
    return a;
}

void xbox_video_set_aspect(double want)
{
    atomic_store(&s_aspect, aspect_in_range(want));
}

/* The shape travels with its frame (frame_shape.h): the game draws a frame for xbox_video_frame_aspect, the renderer
 * shows it at xbox_video_shown_aspect. Both start at the setting. */
static pthread_mutex_t s_shape_lock = PTHREAD_MUTEX_INITIALIZER;
static FrameShape s_shape;

static FrameShape *shape_enter(void)
{
    pthread_mutex_lock(&s_shape_lock);
    if (s_shape.drawn == 0.0)
        frame_shape_start(&s_shape, xbox_video_aspect());
    return &s_shape;
}

static void shape_leave(void)
{
    pthread_mutex_unlock(&s_shape_lock);
}

double xbox_video_frame_aspect(void)
{
    double a = shape_enter()->drawn;
    shape_leave();
    return a;
}

double xbox_video_shown_aspect(void)
{
    double a = shape_enter()->shown;
    shape_leave();
    return a;
}

void xbox_video_frame_end(int by_fence, uint32_t next_fence)
{
    frame_shape_frame_end(shape_enter(), by_fence, next_fence, xbox_video_aspect());
    shape_leave();
}

void xbox_video_flip(uint32_t swap_fence)
{
    frame_shape_flip(shape_enter(), swap_fence);
    shape_leave();
}

NTSTATUS __stdcall xbox_ExQueryNonVolatileSetting(
    ULONG ValueIndex, PULONG Type, PVOID Value, ULONG ValueLength, PULONG ResultLength)
{
    if (!Value)
        return STATUS_INVALID_PARAMETER;

    xbox_log(XBOX_LOG_DEBUG, XBOX_LOG_XBOX,
        "ExQueryNonVolatileSetting: index=0x%02X len=%u", ValueIndex, ValueLength);

    switch (ValueIndex) {
    case XC_LANGUAGE:
        /* English = 1 */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 1;
            if (Type) *Type = 4; /* REG_DWORD */
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case XC_VIDEO:
        /* The widescreen flag, or nothing (4:3) */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = xbox_video_widescreen() ? XC_VIDEO_FLAGS_WIDESCREEN : 0;
            if (Type) *Type = 4; /* REG_DWORD */
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case XC_AUDIO:
        /* Stereo PCM matches the two-channel host output. 1 means mono;
         * advertising AC3 requires an encoded-output path. */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 0x00000000;
            if (Type) *Type = 4; /* REG_DWORD */
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case XC_P_CONTROL_GAMES:
    case XC_P_CONTROL_MOVIES:
        /* Unrestricted. Titles compare their XBE certificate's rating against
         * this and refuse to run (Halo boots to the dashboard) if the console
         * is configured more strictly, so 0 means "no restriction". */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 0;
            if (Type) *Type = 4;
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case XC_DVD_REGION:
        /* Region 1 (North America) */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 1;
            if (Type) *Type = 4;
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case 0x103:
        /* XC_FACTORY_AV_REGION: NTSC-M (0x00400100), as this NTSC-U disc's
         * certificate (region 1) and the DVD region above say. XGetVideoStandard
         * returns its second byte (1 = NTSC-M). Unanswered it was 0 (the
         * default below). From hppoa-xbox-port, where it picked the frame floor. */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 0x00400100;
            if (Type) *Type = 4;
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case 0x104:
        /* XC_FACTORY_GAME_REGION: 1 (North America), with the DVD region and
         * the NTSC-M AV region above. Unanswered it was 0, and a title that
         * picks its language from it (an XDK 5028 title) took UK
         * English. */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 1;
            if (Type) *Type = 4;
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case XC_MISC:
        /* Misc flags: 0 = no special flags */
        if (ValueLength >= sizeof(ULONG)) {
            *(PULONG)Value = 0;
            if (Type) *Type = 4;
            if (ResultLength) *ResultLength = sizeof(ULONG);
        }
        break;

    case XC_TIMEZONE_BIAS:
        /* UTC-5 (Eastern Time) in minutes: -300 */
        if (ValueLength >= sizeof(LONG)) {
            *(PLONG)Value = -300;
            if (Type) *Type = 4;
            if (ResultLength) *ResultLength = sizeof(LONG);
        }
        break;

    default:
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_XBOX,
            "ExQueryNonVolatileSetting: unhandled index 0x%02X", ValueIndex);
        memset(Value, 0, ValueLength);
        if (Type) *Type = 4;
        if (ResultLength) *ResultLength = ValueLength;
        break;
    }

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_ExSaveNonVolatileSetting(
    ULONG ValueIndex, ULONG Type, PVOID Value, ULONG ValueLength)
{
    (void)Type;
    (void)Value;
    (void)ValueLength;

    xbox_log(XBOX_LOG_INFO, XBOX_LOG_XBOX,
        "ExSaveNonVolatileSetting: index=0x%02X len=%u (ignored - read-only on PC)",
        ValueIndex, ValueLength);

    /* Accept writes silently but don't persist them */
    return STATUS_SUCCESS;
}

/* ============================================================================
 * Network / PHY
 *
 * PhyGetLinkState reports Ethernet link status. There is no NIC model here:
 * the nvnet registers are plain memory, the MAC from the EEPROM is zeros, and
 * nothing moves packets. Reporting a link sent FlatOut's network stack into
 * DHCP over that non-device, where it crashed. No link is what a console with
 * no cable plugged in reports, and titles handle it ("no network cable").
 * ============================================================================ */

ULONG __stdcall xbox_PhyGetLinkState(BOOLEAN Verify)
{
    (void)Verify;
    return 0; /* XNET_ETHERNET_LINK_ACTIVE clear: no cable */
}

NTSTATUS __stdcall xbox_PhyInitialize(BOOLEAN ForceReset, PVOID Param2)
{
    (void)ForceReset;
    (void)Param2;
    return STATUS_SUCCESS;
}
