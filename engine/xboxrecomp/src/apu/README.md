# xbox_apu — MCPX APU Audio Emulation

Hardware emulation of the Xbox's MCPX APU (Audio Processing Unit), extracted from [xemu](https://github.com/xemu-project/xemu). The APU is a custom chip with three processors:

- **VP (Voice Processor)** — 256 hardware voices, ADPCM/PCM decode, pitch shifting, envelopes, HRTF 3D audio
- **GP (Global Processor)** — DSP for global effects (reverb, chorus). Currently **stubbed** — effects bypass.
- **EP (Encode Processor)** — DSP for AC3/DTS encoding. Currently **stubbed** — passthrough.

Audio output uses Windows `waveOut` at 48kHz stereo 16-bit.

## Files

| File | LOC | Purpose |
|------|-----|---------|
| `apu.h` | 70 | **Public API** — init, shutdown, MMIO, mixer voices |
| `apu_state.h` | 525 | APU state struct (VP, GP, EP, DSP core, 256 voices) |
| `apu_regs.h` | 366 | MCPX APU register definitions and field masks |
| `apu_core.c` | 762 | MMIO handlers, frame thread, waveOut output, test tone |
| `apu_vp.c` | 1,247 | Voice Processor — decode, resample, mix, envelopes, HRTF |
| `apu_dsp.c` | 90 | GP/EP stubs (mixbin 0/1 passthrough) |
| `apu_mmio_hook.c` | 253 | VEH x86-64 instruction decoder for 0xFE800000+ MMIO |
| `apu_shim.h` | 431 | QEMU compatibility (threads, atomics, clocks → Win32) |
| `apu_debug.h` | 104 | Debug logging macros |
| `fpconv.h` | 70 | IEEE 754 float/int conversion utilities |

## Quick Start

```c
#include "apu.h"

// Initialize APU with pointer to Xbox RAM
// (ram_ptr = native pointer to Xbox VA 0x00000000)
MCPXAPUState *apu = mcpx_apu_init_standalone(ram_ptr);

// Test: play a 440Hz sine tone
mcpx_apu_play_test_tone(apu);

// --- OR use the software mixer for direct PCM playback ---

// Allocate a mixer voice
int voice = apu_mixer_alloc_voice();
APUMixerVoice *v = apu_mixer_get_voice(voice);

// Configure it
v->pcm_data = my_pcm_buffer;     // 16-bit signed PCM
v->pcm_bytes = buffer_size;
v->num_channels = 2;              // 1=mono, 2=stereo
v->sample_rate = 44100;           // Source sample rate
v->volume = 0.8f;                 // 0.0 - 1.0

// Play
apu_mixer_play(voice, 1);  // 1 = looping

// Stop and free
apu_mixer_stop(voice);
apu_mixer_free_voice(voice);

// Shutdown
mcpx_apu_shutdown(apu);
```

## Architecture

```
┌─────────────────────────────────────────────────┐
│                    Xbox Game                     │
│  DirectSound API calls (IDirectSound8)           │
└────────────────────┬────────────────────────────┘
                     │ writes to MMIO registers
                     ▼
┌─────────────────────────────────────────────────┐
│              APU Register Space                  │
│  0xFE800000 - 0xFE87FFFF (512 KB)               │
│  Intercepted via VEH (apu_mmio_hook.c)           │
└────────┬───────────┬───────────┬────────────────┘
         │           │           │
         ▼           ▼           ▼
   ┌──────────┐ ┌─────────┐ ┌─────────┐
   │    VP    │ │   GP    │ │   EP    │
   │256 voices│ │  (stub) │ │  (stub) │
   │ ADPCM/  │ │  effects│ │  encode │
   │  PCM    │ │  bypass │ │  bypass │
   └────┬─────┘ └────┬────┘ └────┬────┘
        │             │           │
        └──────┬──────┘───────────┘
               │ mixed samples
               ▼
   ┌──────────────────────────────┐
   │  host output, 48 kHz s16 x2  │
   │  SDL2 (macOS) / XAudio2 (Win)│
   └──────────────────────────────┘
```

## Two Audio Paths

### 1. Hardware APU Emulation (MMIO)

For games that program the APU directly. The game writes to MMIO registers at 0xFE800000+, which are intercepted by the VEH hook and routed to the APU emulation:

```c
// Game writes: voice 5, set buffer address
*(uint32_t*)(0xFE802000 + 5 * voice_stride + VOICE_BUF_OFFSET) = buffer_addr;

// VEH intercepts → mcpx_apu_mmio_write() → VP processes voice
```

**Output timing.** The frame thread hands the host one block of 256 stereo frames for every eight 32-sample APU frames. With SDL (macOS, Linux) the schedule is the wall clock: block n is due 5333 µs after block n-1, and the thread sleeps in whole milliseconds until it is due. Blocks that are late go out back to back until the schedule is met again; a block more than 100 ms late starts the schedule over at the current time. When SDL holds less than half of its queue goal (8 blocks unless `RECOMP_AUDIO_BLOCKS` says otherwise), one extra block goes out at once without moving the schedule. With XAudio2 (Windows) there is no wall-clock schedule: the thread polls in 1 ms steps while 8 or more blocks are queued, so the device's playback rate sets the pace.

**Interrupts.** The APU drives runtime interrupt line 5 through `xbox_set_irq_line` (kernel/xbox_devbus.c). The line is high while IEN enables the summary bit and at least one enabled cause is pending in ISTS. When the guest writes ISTS to acknowledge causes, the bits are cleared and the line is recomputed and written in one guarded step, so the line always ends at the level ISTS gives.

**Guest memory (DMA).** All APU memory traffic uses guest physical addresses and goes through `apu_phys` (apu_shim.h). That covers the voice descriptors at VPVADDR, the scatter-gather and SSL tables, PCM and ADPCM sample data, the notifier bytes at FENADDR and the completion word written to FEMEMADDR. `apu_phys` keeps the MCPX's 27 address bits, then `xbox_phys_to_guest` (kernel/xbox_devbus.c) picks the address view, checking in this order. (1) An address with the low-RAM tag (bit 26, see kernel/xbox_phys_tag.h) belongs to ordinary RAM, such as a heap buffer whose address came from `MmGetPhysicalAddress`; it is read at the VA without the tag. (2) An untagged address inside the range the contiguous arena has handed out (the pool behind `MmAllocateContiguousMemory`) is read through the arena window at `XBOX_CONTIG_BASE` + address. (3) Any other address is used as a VA unchanged (identity). The resulting VA is an offset from `g_apu_ram_ptr`, the host address of guest VA 0. No buffer is reached through a fixed `0x80000000` alias: the arena window is used only for addresses the arena actually handed out.

The front end's SE2FE_IDLE_VOICE trap raises FETINTSTS once, when it traps; the status is not derived again from FECTL, so DirectSound's ISR, which acknowledges ISTS before it handles the trap and never clears the trap reason, runs once per trap. While the front end is trapped the VP raises no further idle-voice trap in the same frame (the voice traps on a later frame). Test: `engine/tests/test_apu_fe_trap.c`.

**Voice stop.** DirectSound stops a voice with SET_CURRENT_VOICE, SET_VOICE_CFG_FMT and VOICE_OFF per hardware voice; the voice stays in its list with ACTIVE clear. The next VP frame meets it and traps SE2FE_IDLE_VOICE (the trap above), and DirectSound's ISR frees the voice; that is the confirmation its stop waits for. With the wall clock it comes within a block or two (measured: median under 0.1 ms, at most 11 ms). A title that runs the APU on its own clock (`mcpx_apu_ff_*`) must give the APU time while the game waits for a stop, or the wait ends only by DirectSound's 0.5 s system-time watchdog. Test: `engine/tests/test_apu_fe_trap.c`.

**PIO 0x104 and 0x10C** (not in xemu; names ours, `apu_regs.h`). Before DirectSound frees a voice itself (the watchdog) it halts the voice processor: 0x10C(0), notifier 0 (the first 16-byte entry at FENADDR, status byte +15) set IN_PROGRESS, 0x104(2), then it polls for DONE_SUCCESS (667 x 1 us at most); 0x10C(1) after. 0x104 writes notifier 0 DONE_SUCCESS at once (methods run at once here), without an interrupt. 0x10C is accepted and does nothing: its effect on the VP is not known.

### 2. Software Mixer (Direct API)

For games where you've decoded the audio format yourself and just want to play PCM. The mixer provides 64 voice slots with:

- 16-bit signed PCM input (mono or stereo)
- 16.16 fixed-point resampling (any rate → 48kHz)
- Per-voice volume control
- Looping support

```c
int apu_mixer_alloc_voice(void);                    // Returns slot 0-63, or -1
void apu_mixer_free_voice(int slot);
APUMixerVoice *apu_mixer_get_voice(int slot);       // Configure voice params
void apu_mixer_play(int slot, int looping);          // Start playback
void apu_mixer_stop(int slot);                       // Stop playback
```

## MMIO Hook

The APU MMIO hook (`apu_mmio_hook.c`) uses Windows Vectored Exception Handling to intercept memory accesses to the APU register range:

```
Access to 0xFE800000+
  → Page fault (no physical memory there)
  → VEH handler catches EXCEPTION_ACCESS_VIOLATION
  → Decodes the faulting x86-64 instruction (MOV, ADD, XOR, etc.)
  → Routes to mcpx_apu_mmio_read() or mcpx_apu_mmio_write()
  → Advances RIP past the instruction
  → Resumes execution
```

This allows recompiled code to access APU registers using normal memory operations, exactly as the original Xbox code did.

## Voice Processor Details

The VP processes 256 hardware voices per frame:

- **ADPCM decode**: Xbox ADPCM (4-bit, 64-sample blocks)
- **PCM formats**: 8-bit unsigned, 16-bit signed, 24-bit
- **Pitch**: the voice's signed 16-bit pitch word, plus the pitch envelope's share, counts in 1/4096 octave. Each 48 kHz output moves the voice 2^(pitch/4096) source frames on (capped at 64). So 0 plays at the source rate, +4096 one octave up and -4096 one octave down. The samples between source frames come from four-point Hermite interpolation.
- **Envelopes**: Multi-segment amplitude envelopes (attack, decay, sustain, release)
- **HRTF**: Head-Related Transfer Function for 3D positional audio
- **Mixbins**: 32 output channels, voices route to any combination
- **Filters**: Per-voice low-pass/high-pass (IIR biquad)

## Register Map (Key Registers)

```
Offset      Name                   Description
──────────────────────────────────────────────────
0x1000      NV_PAPU_ISTS           Interrupt status
0x1100      NV_PAPU_FECTL          Frontend control
0x2000      NV_PAPU_SECTL          Synth engine control
0x202C      NV_PAPU_VPVADDR        VP voice address base
0x3000+     NV_PAPU_GP*            Global Processor registers
0x4000+     NV_PAPU_EP*            Encode Processor registers
```

Full register definitions in `apu_regs.h`.

## Dependencies

- `qemu_shim.h` (from `../nv2a/`) — QEMU type abstraction layer
- `kernel32.lib` — Win32 threading
- `winmm.lib` — waveOut audio output

## Races between the guest and the frame thread

- **A voice seek is kept.** The guest writes a voice's position (CBO) without the frame lock, and a source fetch that is
  running then can store its own end position over it. The value is also posted as a request (`seek_post`); the voice's
  next resampler call writes it back and starts again from there. Of two seeks close together, the first can play for one
  more block before the second is taken.
- **An interrupt is not lost.** The status bit is set first, then the request (`set_irq`), and the frame thread takes the
  request in one atomic step. The line's level is computed and written under `s_irq_guard`, the guest's acknowledgment
  included, so the last level written is what ISTS gives (`tests/test_apu_pacing.c`, clean under ThreadSanitizer).
