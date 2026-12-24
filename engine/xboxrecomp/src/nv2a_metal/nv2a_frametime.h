/*
 * nv2a_frametime.h -- frame-time histograms for RECOMP_FPS_LOG=1 ([ftime], [present] lines).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Every call is cheap (a bin increment under a lock) and safe from any thread: flips come from the
 * render thread, GPU and presentation times from Metal's callback threads.
 */
#ifndef NV2A_FRAMETIME_H
#define NV2A_FRAMETIME_H

void nv2a_ft_flip(double ms);                       /* interval between two flips */
void nv2a_ft_dump_written(void);                    /* this flip wrote a dump: skip the next interval */
/* A frame's command buffer finished: the GPU time it added (mu_gpu_busy_ms), which is also the gpu series' sample. */
double nv2a_ft_gpu_done(double gpu_start_s, double gpu_end_s);
void nv2a_ft_presented(double presented_s);         /* a drawable's presentedTime (<= 0: never shown) */
/* Print the lines for a window of window_s seconds and start new histograms. */
void nv2a_ft_report(double window_s);

#endif
