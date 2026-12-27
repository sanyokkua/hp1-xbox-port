# xbox_apu — MCPX APU Audio Emulation

Hardware emulation of the Xbox's MCPX APU (Audio Processing Unit), extracted from [xemu](https://github.com/xemu-project/xemu). The APU is a custom chip with three processors:

- **VP (Voice Processor)** — 256 hardware voices, ADPCM/PCM decode, pitch shifting, envelopes, HRTF 3D audio
- **GP (Global Processor)** — DSP for global effects (reverb, chorus). Currently **stubbed** — effects bypass.
- **EP (Encode Processor)** — DSP for AC3/DTS encoding. Currently **stubbed** — passthrough.

The mixed samples go out through SDL2, 48 kHz, stereo, 16-bit.

## Files

| File | Purpose |
|---|---|
| `apu.h` | what the runtime calls: start, stop, register reads and writes |
| `apu_state.h`, `apu_regs.h` | the chip's state; its registers |
| `apu_core.c` | registers, interrupts, the frame thread |
| `apu_vp.c` | the voice processor |
| `apu_dsp.c` | GP and EP: the mix goes through unchanged |
| `apu_xaudio2.c`, `apu_mixmath.h` | the output through SDL2; volume and limiter |
| `apu_ff.h` | the chip on the game's own clock |
| `apu_shim.h`, `apu_debug.h`, `fpconv.h` | helpers |
| `apu_mmio_hook.c` | for Windows; on a Mac it holds only one variable |

The chip's registers are at 0xFE800000 (512 KB). The translated code calls the runtime for these addresses, and the port's host code
(`engine/src/common/boot.c`) passes them to `mcpx_apu_mmio_read` and `mcpx_apu_mmio_write`.

## How it behaves

**Output timing.** The frame thread hands the host one block of 256 stereo frames for every eight 32-sample APU frames. The schedule is the wall clock: block n is due 5333 µs after block n-1, and the thread sleeps in whole milliseconds until it is due. Blocks that are late go out back to back until the schedule is met again; a block more than 100 ms late starts the schedule over at the current time. When SDL holds less than half of its queue goal (8 blocks unless `RECOMP_AUDIO_BLOCKS` says otherwise), one extra block goes out at once without moving the schedule.

**Interrupts.** The APU drives runtime interrupt line 5 through `xbox_set_irq_line` (kernel/xbox_devbus.c). The line is high while IEN enables the summary bit and at least one enabled cause is pending in ISTS. When the guest writes ISTS to acknowledge causes, the bits are cleared and the line is recomputed and written in one guarded step, so the line always ends at the level ISTS gives.

**Guest memory (DMA).** All APU memory traffic uses guest physical addresses and goes through `apu_phys` (apu_shim.h). That covers the voice descriptors at VPVADDR, the scatter-gather and SSL tables, PCM and ADPCM sample data, the notifier bytes at FENADDR and the completion word written to FEMEMADDR. `apu_phys` keeps the MCPX's 27 address bits, then `xbox_phys_to_guest` (kernel/xbox_devbus.c) picks the address view, checking in this order. (1) An address with the low-RAM tag (bit 26, see kernel/xbox_phys_tag.h) belongs to ordinary RAM, such as a heap buffer whose address came from `MmGetPhysicalAddress`; it is read at the VA without the tag. (2) An untagged address inside the range the contiguous arena has handed out (the pool behind `MmAllocateContiguousMemory`) is read through the arena window at `XBOX_CONTIG_BASE` + address. (3) Any other address is used as a VA unchanged (identity). The resulting VA is an offset from `g_apu_ram_ptr`, the host address of guest VA 0. No buffer is reached through a fixed `0x80000000` alias: the arena window is used only for addresses the arena actually handed out.

The front end's SE2FE_IDLE_VOICE trap raises FETINTSTS once, when it traps; the status is not derived again from FECTL, so DirectSound's ISR, which acknowledges ISTS before it handles the trap and never clears the trap reason, runs once per trap. While the front end is trapped the VP raises no further idle-voice trap in the same frame (the voice traps on a later frame). Test: `engine/tests/test_apu_fe_trap.c`.

**Voice stop.** DirectSound stops a voice with SET_CURRENT_VOICE, SET_VOICE_CFG_FMT and VOICE_OFF per hardware voice; the voice stays in its list with ACTIVE clear. The next VP frame meets it and traps SE2FE_IDLE_VOICE (the trap above), and DirectSound's ISR frees the voice; that is the confirmation its stop waits for. With the wall clock it comes within a block or two (measured: median under 0.1 ms, at most 11 ms). A title that runs the APU on its own clock (`mcpx_apu_ff_*`) must give the APU time while the game waits for a stop, or the wait ends only by DirectSound's 0.5 s system-time watchdog. Test: `engine/tests/test_apu_fe_trap.c`.

**PIO 0x104 and 0x10C** (not in xemu; names ours, `apu_regs.h`). Before DirectSound frees a voice itself (the watchdog) it halts the voice processor: 0x10C(0), notifier 0 (the first 16-byte entry at FENADDR, status byte +15) set IN_PROGRESS, 0x104(2), then it polls for DONE_SUCCESS (667 x 1 us at most); 0x10C(1) after. 0x104 writes notifier 0 DONE_SUCCESS at once (methods run at once here), without an interrupt. 0x10C is accepted and does nothing: its effect on the VP is not known.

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

## Races between the guest and the frame thread

- **A voice seek is kept.** The guest writes a voice's position (CBO) without the frame lock, and a source fetch that is
  running then can store its own end position over it. The value is also posted as a request (`seek_post`); the voice's
  next resampler call writes it back and starts again from there. Of two seeks close together, the first can play for one
  more block before the second is taken.
- **An interrupt is not lost.** The status bit is set first, then the request (`set_irq`), and the frame thread takes the
  request in one atomic step. The line's level is computed and written under `s_irq_guard`, the guest's acknowledgment
  included, so the last level written is what ISTS gives (`engine/tests/test_apu_pacing.c`, clean under ThreadSanitizer).
