// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C SM8250 LPASS Tertiary TDM PCM Ring & IOAudio2 Bridge Engine
 * for Xiaomi Pad 5 Pro 12.4 (dagu, Quad CS35L41 + WCD938x).
 *
 * Bridges macOS IOAudio2Device render buffers (48 kHz / 96 kHz stereo 16-bit or 24-bit)
 * to the 4-speaker Tertiary TDM (`tert_tdm`) stream feeding TL/TR/BR/BL CS35L41 amplifiers,
 * with synchronized emergency mute when any amplifier reports short/overtemp/OVP faults.
 */
#ifndef DAGU_AUDIO_PCM_BRIDGE_H
#define DAGU_AUDIO_PCM_BRIDGE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguAudioCs35l41.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DAGU_PCM_RING_FRAMES        1024U  /* ~21.3 ms @ 48 kHz; power-of-two for fast wrap */
#define DAGU_PCM_RING_MASK          (DAGU_PCM_RING_FRAMES - 1U)
#define DAGU_PCM_CHANNELS           2U     /* Stereo L/R mirrored to quad TL/BL + TR/BR via TDM slots */

typedef struct dagu_pcm_frame {
    int32_t left;   /* Signed 24-bit/32-bit PCM sample */
    int32_t right;
} dagu_pcm_frame_t;

typedef struct dagu_pcm_ring {
    uint32_t         sample_rate_hz;
    uint8_t          bit_depth;      /* 16 or 24 */
    uint8_t          running;
    uint8_t          emergency_muted;
    uint32_t         wr_idx;
    uint32_t         rd_idx;
    uint64_t         frames_written;
    uint64_t         frames_played;
    uint32_t         underruns;
    uint32_t         overruns;
    dagu_pcm_frame_t slots[DAGU_PCM_RING_FRAMES];
} dagu_pcm_ring_t;

static inline void
dagu_pcm_ring_init(dagu_pcm_ring_t *r, uint32_t rate_hz, uint8_t bit_depth)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->sample_rate_hz = (rate_hz == 96000U) ? 96000U : 48000U;
    r->bit_depth = (bit_depth == 16U) ? 16U : 24U;
    r->running = 1U;
}

static inline uint32_t
dagu_pcm_ring_buffered(const dagu_pcm_ring_t *r)
{
    if (!r) return 0U;
    uint32_t wr = __atomic_load_n(&r->wr_idx, __ATOMIC_ACQUIRE);
    uint32_t rd = __atomic_load_n(&r->rd_idx, __ATOMIC_ACQUIRE);
    return wr - rd;
}

/* Push interleaved stereo 16-bit PCM frames from macOS IOAudio2 render engine into ring (ARM64 SPSC release) */
static inline uint32_t
dagu_pcm_ring_write_s16(dagu_pcm_ring_t *r, const int16_t *interleaved_lr, uint32_t frames)
{
    if (!r || !interleaved_lr || !r->running) return 0U;
    uint32_t pushed = 0U;
    uint32_t wr = __atomic_load_n(&r->wr_idx, __ATOMIC_RELAXED);
    uint32_t rd = __atomic_load_n(&r->rd_idx, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < frames; i++) {
        if ((wr - rd) >= DAGU_PCM_RING_FRAMES) {
            rd = __atomic_load_n(&r->rd_idx, __ATOMIC_ACQUIRE);
            if ((wr - rd) >= DAGU_PCM_RING_FRAMES) {
                r->overruns++;
                break;
            }
        }
        uint32_t pos = wr & DAGU_PCM_RING_MASK;
        /* Sign-extend 16-bit sample into 24-bit TDM word (left-aligned * 256, UB-free for negative PCM) */
        r->slots[pos].left  = ((int32_t)interleaved_lr[i * 2U + 0U]) * 256;
        r->slots[pos].right = ((int32_t)interleaved_lr[i * 2U + 1U]) * 256;
        wr++;
        __atomic_store_n(&r->wr_idx, wr, __ATOMIC_RELEASE);
        r->frames_written++;
        pushed++;
    }
    return pushed;
}

/* Drain `frames` stereo TDM frames for LPASS Tertiary TDM DMA (slot0=L, slot1=R, ARM64 SPSC acquire/release).
 * Outputs pure silence on underrun or emergency speaker-fault mute. */
static inline uint32_t
dagu_pcm_ring_drain_tdm(dagu_pcm_ring_t *r, int32_t *tdm_out_lr, uint32_t frames)
{
    if (!r || !tdm_out_lr) return 0U;
    uint32_t real_frames = 0U;
    uint32_t rd = __atomic_load_n(&r->rd_idx, __ATOMIC_RELAXED);
    uint32_t wr = __atomic_load_n(&r->wr_idx, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < frames; i++) {
        if (!r->running || (wr - rd) == 0U) {
            wr = __atomic_load_n(&r->wr_idx, __ATOMIC_ACQUIRE);
            if (!r->running || (wr - rd) == 0U) {
                tdm_out_lr[i * 2U + 0U] = 0;
                tdm_out_lr[i * 2U + 1U] = 0;
                if (r->running) r->underruns++;
                continue;
            }
        }
        uint32_t pos = rd & DAGU_PCM_RING_MASK;
        if (__atomic_load_n(&r->emergency_muted, __ATOMIC_ACQUIRE)) {
            tdm_out_lr[i * 2U + 0U] = 0;
            tdm_out_lr[i * 2U + 1U] = 0;
        } else {
            tdm_out_lr[i * 2U + 0U] = r->slots[pos].left;
            tdm_out_lr[i * 2U + 1U] = r->slots[pos].right;
        }
        rd++;
        __atomic_store_n(&r->rd_idx, rd, __ATOMIC_RELEASE);
        r->frames_played++;
        real_frames++;
    }
    return real_frames;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_AUDIO_PCM_BRIDGE_H */
