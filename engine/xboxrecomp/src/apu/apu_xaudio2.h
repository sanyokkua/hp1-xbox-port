/**
 * Host audio output through SDL. The xa2_ names are from the first back end,
 * XAudio2, which is gone.
 */
#ifndef APU_XAUDIO2_H
#define APU_XAUDIO2_H

#include <stddef.h>
#include <stdint.h>

/* Open the SDL output device. Returns 1 on success, 0 on failure. */
int xa2_init(void);

/* Close the output device and release all resources. */
void xa2_shutdown(void);

/* Returns 1 while the output device is open. */
int xa2_is_active(void);

/* Submit interleaved stereo 16-bit samples. Returns 1 if accepted. */
int xa2_submit_samples(const int16_t *samples, int num_samples);

/* Get the preferred buffer size in samples. */
int xa2_get_buffer_size(void);

/* xa2_queued: pending output, counted in whole 256-frame units (0 while no
 * device is open). xa2_queue_target: the configured queue depth, also in
 * 256-frame units, that the frame thread works toward. */
int xa2_queued(void);
int xa2_queue_target(void);

/* Stop the output (1) or start it again (0); a start first throws away what is
 * still queued. For the Mac host's main thread, at quit. */
void xa2_pause(int on);

/* Output counters since start. clipped and peak look at the samples before
 * the volume and limiter. xa2_get_stats may run on any thread: it reads each
 * counter atomically and takes peak back to 0; the rest keep counting. */
typedef struct {
    uint64_t submitted;   /* blocks accepted */
    uint64_t dropped;     /* capacity rejections: blocks refused at the queue limit */
    uint64_t underruns;   /* playback starvation: queue found empty after priming */
    uint64_t clipped;     /* input samples at |x| >= 32767 */
    uint64_t samples;     /* stereo frames accepted */
    int peak;             /* max |x| of the input since the last read */
} Xa2Stats;
void xa2_get_stats(Xa2Stats *out);

/* Master volume 0..1 (clamped), 0.5 by default. */
void xa2_set_master_volume(float v);

/* Silence the output (1) or not (0), the master volume kept: a game's fast-forward. The audio still runs. */
void xa2_set_mute(int on);

/* Volume, then the soft limiter (linear to 80 % of full scale), then
 * truncation to int16, for n int16 values (not frames). in may equal out. */
void apu_output_safety(const int16_t *in, int16_t *out, int n);

/* Writes `bytes` of `data` to a new file at `path`. Returns 1 when the file
 * opened, took every byte and closed without error, else 0. */
int apu_dump_write(const char *path, const void *data, size_t bytes);

#endif /* APU_XAUDIO2_H */
