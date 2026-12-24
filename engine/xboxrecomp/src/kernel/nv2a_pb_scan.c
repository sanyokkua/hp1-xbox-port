/*
 * Read-only survey of the pushbuffer a title submits.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; nothing
 * here executes them, so the framebuffer stays black however far the game
 * gets. Before any of that can be made to draw, the question is what it
 * actually asks for -- which methods, on which object classes, how many of
 * them -- because that is the difference between "the existing PGRAPH
 * translator nearly covers this" and "this needs a real one".
 *
 * Purely a reader: it walks the buffer and counts, and never writes to guest
 * memory or to the GPU state. Enabled with RECOMP_PB_SCAN.
 *
 * Pushbuffer encoding (NV20/NV2A), one dword per command header:
 *   (w & 0xE0030003) == 0x00000000  increasing methods
 *   (w & 0xE0030003) == 0x40000000  non-increasing (same method, count params)
 *   (w & 0x00000003) == 0x00000001  jump
 *   (w & 0x00000003) == 0x00000002  call
 *   (w & 0xFFFF0003) == 0x00020000  return
 * For a method header: count = (w >> 18) & 0x7FF, subchannel = (w >> 13) & 7,
 * method = w & 0x1FFC.
 */
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>   /* ptrdiff_t */
#include <stdlib.h>
#include <string.h>

extern ptrdiff_t xbox_GetMemoryOffset(void);

#define PB_MAX_METHODS 4096

static struct { uint32_t method, subch, count; } s_seen[PB_MAX_METHODS];
static int s_seen_count;

/* Parse health. An inventory is only worth reading if the walk stayed in step
 * with the command stream: a decoder that desynchronises produces plausible
 * looking method numbers out of parameter data, and the counts then describe
 * nothing. Unrecognised words are the tell. */
static uint32_t s_tot_words, s_tot_unknown, s_tot_jumps, s_tot_segments;

/* Executing is opt-in separately from surveying: a survey is read-only, while
 * the executor writes to guest memory. */
extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern void nv2a_pb_exec_report(void);
extern uint32_t nv2a_pb_exec_run(uint32_t subch, uint32_t method, int noninc,
                                 const uint32_t *words, uint32_t count);
/* RECOMP_PB_EXEC and RECOMP_PB_SCAN, read on the first walk. */
static int s_exec_enabled = -1;
static int s_count_methods;

/* Slot + 1 of each (subchannel, method) in s_seen. note() runs for every
 * pushbuffer word, so a linear search here was the executor's largest cost
 * (about 40% of its thread in X-Men Legends' levels). */
static uint16_t s_seen_slot[8][0x2000 / 4];

static void note(uint32_t subch, uint32_t method)
{
    uint16_t *slot = &s_seen_slot[subch & 7][(method & 0x1FFC) / 4];

    if (*slot) {
        s_seen[*slot - 1].count++;
        return;
    }
    if (s_seen_count >= PB_MAX_METHODS) {
        /* Silently dropping past the cap is how a truncated inventory reads as
         * "the title never does that" -- exactly the wrong conclusion when the
         * inventory is being used to decide what to implement. */
        static int warned;
        if (!warned) {
            warned = 1;
            fprintf(stderr, "[PB] method table full at %d -- inventory is"
                            " truncated\n", PB_MAX_METHODS);
        }
    }
    if (s_seen_count < PB_MAX_METHODS) {
        s_seen[s_seen_count].method = method;
        s_seen[s_seen_count].subch  = subch;
        s_seen[s_seen_count].count  = 1;
        s_seen_count++;
        *slot = (uint16_t)s_seen_count;
    }
}

/* NV097 (Kelvin 3D class) methods worth naming. The point of the survey is to
 * decide what a translator has to implement, and a bare method number does not
 * answer that -- "0x1808 x412" only means something once it reads
 * INLINE_ARRAY. Unnamed ones still get counted. */
static const struct { uint32_t m; const char *name; } NV097_NAMES[] = {
    { 0x0000, "SET_OBJECT" },
    { 0x0100, "NO_OPERATION" },
    { 0x0104, "SET_WARNING_ENABLE" },
    { 0x0130, "SET_FLIP_READ" },
    { 0x0200, "SET_SURFACE_CLIP_HORIZONTAL" },
    { 0x0204, "SET_SURFACE_CLIP_VERTICAL" },
    { 0x0208, "SET_SURFACE_FORMAT" },
    { 0x020C, "SET_SURFACE_PITCH" },
    { 0x0210, "SET_SURFACE_COLOR_OFFSET" },
    { 0x0214, "SET_SURFACE_ZETA_OFFSET" },
    { 0x0300, "SET_ALPHA_TEST_ENABLE" },
    { 0x0304, "SET_BLEND_ENABLE" },
    { 0x030C, "SET_DEPTH_TEST_ENABLE" },
    { 0x0310, "SET_DITHER_ENABLE" },
    { 0x0314, "SET_LIGHTING_ENABLE" },
    { 0x033C, "SET_CULL_FACE_ENABLE" },
    { 0x0340, "SET_DEPTH_MASK" },
    { 0x0350, "SET_CLEAR_DEPTH_VALUE" },
    { 0x1D8C, "SET_CLEAR_DEPTH" },
    { 0x1D90, "SET_COLOR_CLEAR_VALUE" },
    { 0x1D94, "CLEAR_SURFACE" },
    { 0x1D6C, "SET_ZSTENCIL_CLEAR" },
    { 0x0B80, "SET_TRANSFORM_PROGRAM" },
    { 0x0B00, "SET_TRANSFORM_CONSTANT" },
    { 0x1720, "SET_VERTEX_DATA_ARRAY_OFFSET" },
    { 0x1760, "SET_VERTEX_DATA_ARRAY_FORMAT" },
    { 0x17FC, "SET_BEGIN_END" },
    { 0x1800, "ARRAY_ELEMENT16" },
    { 0x1808, "INLINE_ARRAY" },
    { 0x1810, "DRAW_ARRAYS" },
    { 0x1B00, "SET_TEXTURE_OFFSET" },
    { 0x1B04, "SET_TEXTURE_FORMAT" },
    { 0x1B08, "SET_TEXTURE_ADDRESS" },
    { 0x1B0C, "SET_TEXTURE_CONTROL0" },
    { 0x1B14, "SET_TEXTURE_IMAGE_RECT" },
    { 0x0FD8, "SET_COMBINER_*" },
    { 0x0000, NULL },
};

static const char *nv097_name(uint32_t m)
{
    int i;
    for (i = 0; NV097_NAMES[i].name; i++)
        if (NV097_NAMES[i].m == m)
            return NV097_NAMES[i].name;
    return "";
}

void nv2a_pb_scan_report(void)
{
    int i;

    if (s_exec_enabled > 0)
        nv2a_pb_exec_report();
    if (!s_seen_count || !getenv("RECOMP_PB_SCAN"))
        return;
    fprintf(stderr, "[PB] %u segments, %u words, %u jumps, %u unrecognised"
                    " -- %d distinct (subchannel, method) pairs\n",
            s_tot_segments, s_tot_words, s_tot_jumps, s_tot_unknown,
            s_seen_count);
    for (i = 0; i < s_seen_count; i++)
        fprintf(stderr, "  [PB]   subch %u  method 0x%04X  x%-6u %s\n",
                s_seen[i].subch, s_seen[i].method, s_seen[i].count,
                nv097_name(s_seen[i].method));
    fflush(stderr);
}

/* Walk the pushbuffer the way the GPU's DMA engine does, from our own read
 * position up to the title's DMA_PUT.
 *
 * This used to scan only the bytes between the previous PUT and this one,
 * stop at the first jump, skip subroutine calls, and skip the whole segment
 * whenever PUT wrapped back to the start of the ring. Each of those drops
 * commands: XDK D3D sends state and vertex-program uploads through CALLs into
 * pre-built pushbuffers, and every wrap lost a segment. What survived drew
 * with stale state -- untransformed meshes run through the pre-transformed
 * pass-through program, garbled text.
 *
 * So: keep a GET of our own (physical, like the register), follow JUMP and
 * CALL/RETURN (NV2A has one level of subroutine), and stop when GET reaches
 * PUT. Addresses are physical; the contiguous window at XBOX_CONTIG_BASE is
 * the physical view.
 *
 * ponytail: if the walk desynchronises (a run of words that decode as
 * nothing), GET snaps to PUT rather than wandering through guest RAM. */
#define PB_PHYS_MASK 0x0FFFFFFCu
#define PB_RAM_BYTES (64u * 1024u * 1024u)   /* XBOX_CONTIG_SIZE */

/* A jump or call outside RAM means the walk is reading data as commands. */
/* The last command headers decoded, so a desync can be traced back to the
 * command that caused it. */
#define PB_HIST 8
static struct { uint32_t at, w; } s_hist[PB_HIST];
static unsigned s_hist_n;
/* The last jumps/calls/returns taken, and resyncs (w = 0xFFFFFFFF). */
static struct { uint32_t at, w, to; } s_flow[PB_HIST];
static unsigned s_flow_n;
static void pb_flow(uint32_t at, uint32_t w, uint32_t to)
{
    s_flow[s_flow_n % PB_HIST].at = at;
    s_flow[s_flow_n % PB_HIST].w = w;
    s_flow[s_flow_n % PB_HIST].to = to;
    s_flow_n++;
}

static int pb_bad_target(uint32_t w, uint32_t at, uint32_t target, uint32_t put)
{
    static unsigned total;
    unsigned k;
    if (target < PB_RAM_BYTES)
        return 0;
    if (++total <= 16 || total % 100 == 0) {
        fprintf(stderr, "  [PB] bad target #%u 0x%08X from word 0x%08X at 0x%08X"
                        " (PUT 0x%08X); resync\n", total, target, w, at, put);
        if (total <= 4)
            for (k = 0; k < PB_HIST && k < s_hist_n; k++) {
                unsigned i = (s_hist_n - 1 - k) % PB_HIST;
                fprintf(stderr, "  [PB]   earlier header 0x%08X at 0x%08X\n",
                        s_hist[i].w, s_hist[i].at);
            }
        if (total <= 4)
            for (k = 0; k < PB_HIST && k < s_flow_n; k++) {
                unsigned i = (s_flow_n - 1 - k) % PB_HIST;
                fprintf(stderr, "  [PB]   earlier flow 0x%08X at 0x%08X -> 0x%08X\n",
                        s_flow[i].w, s_flow[i].at, s_flow[i].to);
            }
    }
    return 1;
}
static uint32_t s_get = 0xFFFFFFFFu, s_ret;
static int      s_in_call;

/* The title moved GET itself: XDK D3D resets the ring by writing DMA_PUT and
 * DMA_GET together (CDevice::KickOff's restart path). Walking on from the old
 * position would read whatever lies between as commands. */
void nv2a_pb_resync(uint32_t get_phys)
{
    pb_flow(s_get, 0xFFFFFFFFu, get_phys & PB_PHYS_MASK);
    s_get = get_phys & PB_PHYS_MASK;
    s_in_call = 0;
}

/* Why a walk stopped. Only PB_STOP_AT_PUT is a walk that stayed in step with
 * the stream; the others mean the decoder lost it. */
typedef enum {
    PB_STOP_AT_PUT,      /* reached the title's PUT */
    PB_STOP_OUT_OF_RAM,  /* the read position left the 64 MB of RAM */
    PB_STOP_RUNAWAY,     /* the per-walk word budget or the unknown-word budget ran out */
    PB_STOP_BAD_TARGET,  /* a jump or call pointed outside RAM */
} PbStop;

#define PB_WALK_WORD_BUDGET    0x400000u   /* words in one walk */
#define PB_WALK_UNKNOWN_BUDGET 64u         /* undecodable words since the last good command */

typedef struct {
    uint32_t get;                          /* read position, physical; the walk's own copy */
    uint32_t words, jumps, unknown;
} PbWalk;

/* Decodes from w->get towards put and returns why it stopped. It moves only
 * its own cursor; what the scan's position becomes is the caller's choice. */
static PbStop pb_walk(PbWalk *w, const uint8_t *mem, uint32_t put)
{
    while (w->get != put) {
        const uint32_t at = w->get;
        uint32_t word, target;

        /* DMA_GET follows the walk (NV_USER + 0x44): everything before it has
         * been executed. XDK D3D's fence wait reads GET to decide whether to
         * patch a NOP into the ring; a GET that lagged behind made it patch
         * commands that had already run. */
        if (s_exec_enabled)
            *(volatile uint32_t *)(mem + 0xFD800044u) = at;

        if (at >= PB_RAM_BYTES)
            return PB_STOP_OUT_OF_RAM;
        word = *(const uint32_t *)(mem + (0x80000000u | at));
        s_hist[s_hist_n % PB_HIST].at = at;
        s_hist[s_hist_n % PB_HIST].w = word;
        s_hist_n++;

        if (++w->words > PB_WALK_WORD_BUDGET || w->unknown > PB_WALK_UNKNOWN_BUDGET)
            return PB_STOP_RUNAWAY;
        w->get = (at + 4) & PB_PHYS_MASK;

        if ((word & 0xE0000003u) == 0x20000000u || (word & 3u) == 1u) {   /* old-style jump, jump */
            target = (word & 3u) == 1u ? word & 0xFFFFFFFCu : word & 0x1FFFFFFCu;
            if (pb_bad_target(word, at, target, put))
                return PB_STOP_BAD_TARGET;
            pb_flow(at, word, target);
            w->get = target;
            w->jumps++;
            continue;
        }
        if ((word & 3u) == 2u) {                                          /* call */
            target = word & 0xFFFFFFFCu;
            if (pb_bad_target(word, at, target, put))
                return PB_STOP_BAD_TARGET;
            s_ret = w->get;
            s_in_call = 1;
            pb_flow(at, word, target);
            w->get = target;
            continue;
        }
        if ((word & 0xFFFF0003u) == 0x00020000u) {                        /* return */
            if (s_in_call) {
                pb_flow(at, word, s_ret);
                w->get = s_ret;
                s_in_call = 0;
            }
            continue;
        }
        if ((word & 0x00030003u) == 0u) {
            uint32_t count  = (word >> 18) & 0x7FFu;
            uint32_t subch  = (word >> 13) & 7u;
            uint32_t method =  word & 0x1FFCu;
            int noninc = (word & 0xE0000000u) == 0x40000000u;

            /* Whole runs the executor can take at once (index lists, constant
             * uploads): the same effect as word by word, a call per run. */
            if (s_exec_enabled && !s_count_methods && count > 1
                && (uint64_t)w->get + 4ull * count <= PB_RAM_BYTES) {
                uint32_t took = nv2a_pb_exec_run(subch, method, noninc,
                                                 (const uint32_t *)(mem + (0x80000000u | w->get)), count);
                if (took) {
                    w->get = (w->get + 4 * took) & PB_PHYS_MASK;
                    w->words += took;
                    w->unknown = 0;
                    continue;
                }
            }
            for (uint32_t i = 0; i < count && w->get < PB_RAM_BYTES; i++) {
                uint32_t m = noninc ? method : method + i * 4;
                uint32_t param = *(const uint32_t *)(mem + (0x80000000u | w->get));
                if (s_count_methods)
                    note(subch, m);
                /* Same walk, two consumers: the survey counts, the executor
                 * acts. Keeping them on one decode means they can never
                 * disagree about what the stream said. */
                if (s_exec_enabled)
                    nv2a_pb_exec_method(subch, m, param);
                w->get = (w->get + 4) & PB_PHYS_MASK;
                w->words++;
            }
            w->unknown = 0;
            continue;
        }
        w->unknown++;
    }
    return PB_STOP_AT_PUT;
}

void nv2a_pb_scan(uint32_t put_phys)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint32_t put = put_phys & PB_PHYS_MASK;
    PbWalk walk;

    if (s_exec_enabled < 0) {
        s_exec_enabled = getenv("RECOMP_PB_EXEC") != NULL;
        s_count_methods = getenv("RECOMP_PB_SCAN") != NULL;
    }
    if (!s_exec_enabled && !s_count_methods)
        return;
    if (s_get == 0xFFFFFFFFu) {               /* never resynced: start at PUT */
        s_get = put;
        return;
    }

    memset(&walk, 0, sizeof walk);
    walk.get = s_get;
    switch (pb_walk(&walk, mem, put)) {
    case PB_STOP_AT_PUT:
        s_get = walk.get;                     /* == put */
        break;
    case PB_STOP_OUT_OF_RAM:
    case PB_STOP_RUNAWAY:
    case PB_STOP_BAD_TARGET:
        /* Out of step with the stream: give up on the words up to PUT rather
         * than read further guest memory as commands. The next walk starts
         * from the title's position. */
        s_get = put;
        break;
    }

    s_tot_words += walk.words;
    s_tot_unknown += walk.unknown;
    s_tot_jumps += walk.jumps;
    s_tot_segments++;
}
