/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * audio_fw: DSP (HiFi4 CP) audio firmware for the CSK6 / Retevis C62, serving
 * OpenRTX's c62 audio driver. Module map, threads and data flow: README.md.
 *
 * This header holds the PCM format, the shared audio state and the interfaces
 * between the modules:
 *
 *   main.c          boot, XOS threads, LSF bring-up sequence
 *   af_service.c    binder services (ServiceManager, AudioFlinger, Policy,
 *                   Track, Record) behind five LSF properties
 *   streams.c       ICStreams 0/1/3 and the frame-level data path
 *                   (capture_stream_put, playback_render)
 *   audio_pump.c    10 ms scheduler moving frames between codec and streams
 *   capture_*.c     capture backend: ADC01 (capture_adc.c) or a test tone
 *   playback_*.c    playback backend: DAC01 (playback_dac.c) or a null sink
 *   fault.c         fault reporting (XOS fatal errors, LSF assertions)
 */
#ifndef AUDIO_FW_H
#define AUDIO_FW_H

#include <stdbool.h>
#include <stdint.h>

#include "xos.h"
#include "ic_stream.h"

/* ---- formats ------------------------------------------------------------------
 *
 * The codec runs at a fixed format: ADC01 and DAC01 at 48 kHz, 16-bit,
 * interleaved stereo. Channel assignment, as OpenRTX's codec driver expects it:
 *   capture  left = microphone,  right = BK4819 RX audio
 *   playback left = speaker,     right = BK4819 TX audio
 * Audio moves in frames of FRAME_MS.
 */

#define FRAME_MS             10
#define SAMPLE_BYTES         2		/* int16_t */
#define CODEC_RATE           48000
#define CODEC_CHANNELS       2		/* interleaved L, R */
#define CODEC_FRAME_SAMPLES  (CODEC_RATE / 1000 * FRAME_MS)	/* per channel: 480 */
#define CODEC_FRAME_VALUES   (CODEC_FRAME_SAMPLES * CODEC_CHANNELS)	/* int16 values: 960 */
#define CODEC_FRAME_BYTES    (CODEC_FRAME_VALUES * SAMPLE_BYTES)	/* 1920 */

/* Codec channels a stream carries: bit n is codec channel n. */
enum stream_channels {
	STREAM_LEFT = 1 << 0,
	STREAM_RIGHT = 1 << 1,
	STREAM_STEREO = STREAM_LEFT | STREAM_RIGHT,
};

/* Format of a stream to or from the ARM. */
struct stream_format {
	uint32_t rate;			/* Hz */
	enum stream_channels channels;
};

/* Playback tracks: one per playback ICStream (0 and 1), on disjoint codec channels. */
#define TRACK_COUNT 2

/* Frames of buffering in each ICStream FIFO (DSP <-> ARM). */
#define STREAM_FIFO_FRAMES 4

/* Frames per codec DMA ring (one DMA transfer, re-armed once per ring). */
#define CODEC_RING_FRAMES  4

/* Playback jitter buffer: frames queued from the ARM before the DAC plays
 * them, after a track start and after every underrun. */
#define PLAYBACK_PRIME_FRAMES 2

/* The DAC keeps playing silence this long after the last track stopped, then
 * goes to standby (DMA stopped, codec stays powered, as in the stock image).
 * Overridable at build time, e.g. to exercise the standby path in tests. */
#ifndef DAC_STANDBY_MS
#define DAC_STANDBY_MS     3000
#endif

/*
 * AP SYS_RAM bank 4 (0x200C0000, 64 KB): addressable at the same address by
 * both cores and by the CP's DMA. Holds everything the ARM reads or writes
 * directly (ICStream FIFOs and shares, control blocks, LSF allocator pools)
 * and the codec DMA rings. Cached on the CP (write-back): every hand-over to
 * the ARM or to a DMA engine is preceded by a writeback, every read of data
 * written by them by an invalidate.
 */
#define SHARE_SRAM __attribute__((section(".share_sram.data"), aligned(IC_MAX_DCACHE_LINESIZE)))

/* ---- shared audio state -----------------------------------------------------
 *
 * Written by the service thread (af_service.c, binder calls from the ARM),
 * read by the pump thread (audio_pump.c, higher priority). Single-word fields,
 * so a reader sees either the old or the new value; `volatile` keeps the pump
 * from caching them across its loop. Requests that must not be lost
 * (flushes) are sequence counters, not flags.
 */
struct af_track {
	volatile bool alive;		/* createTrack .. unref */
	volatile bool running;		/* start .. stop / pause */
	volatile bool muted;
	volatile uint32_t flush_seq;	/* incremented per flush request */
};

struct af_state {
	volatile bool record_alive;	/* openRecord .. unref */
	volatile bool record_running;	/* start .. stop */
	struct af_track track[TRACK_COUNT];	/* index = playback ICStream */

	volatile bool master_mute;
	volatile int32_t master_volume_q12;	/* master volume, 4.12 fixed point */

	/* setParameters values, in dB for the gains */
	volatile int32_t sampling_rate;
	volatile int32_t in_channels;
	volatile int32_t adc_gain_a[2], adc_gain_d[2];	/* [0] left, [1] right */
	volatile int32_t dac_gain_a[2], dac_gain_d[2];
#ifdef AUDIO_FW_AA
	/* adaptive audio (aa_fw.c), setParameters values */
	volatile int32_t aa_enable;	/* 0: nothing processed */
	volatile int32_t aa_ns_rx;	/* receive noise suppression: 0 off, 1-3: 6, 12, 20 dB */
	volatile int32_t aa_ns_rx_gain;	/* 0.1 dB: how much louder the network hears the input */
#endif
};

extern struct af_state g_af;

static inline bool
tracks_running(void)
{
	for (unsigned int t = 0; t < TRACK_COUNT; t++)
		if (g_af.track[t].running)
			return true;
	return false;
}

/* ---- af_service.c ------------------------------------------------------------ */

int af_service_init(void);			/* export + register the properties */
int32_t af_service_task(void *arg, int32_t unused);	/* XOS thread entry */
uint32_t af_track_volume_q12(unsigned int track);	/* left << 16 | right, 4.12 */
void af_track_set_underrun(unsigned int track, bool underrun);	/* cblk->flowControlFlag */

/* ---- streams.c --------------------------------------------------------------- */

extern const struct stream_format codec_format;	/* 48 kHz stereo */
unsigned int stream_channel_count(const struct stream_format *f);
unsigned int stream_frame_samples(const struct stream_format *f);	/* per channel */
int streams_create(void);			/* before lsf_connect() */
void streams_wait_connected(void);		/* after the ARM's StreamManager_connect() */
bool stream_format_supported(const struct stream_format *f);	/* 8, 16, 24, 48 kHz */
void capture_stream_open(const struct stream_format *f);	/* record open, nothing running */
void capture_stream_reset(void);		/* record start: forget earlier audio */
bool capture_stream_put(const int16_t *frame);	/* codec frame; false: ARM FIFO full, dropped */
void playback_stream_open(unsigned int track, const struct stream_format *f);	/* track not alive */
void playback_render(int16_t *frame);		/* next 10 ms of all tracks; NULL discards */

/* ---- capture backend (capture_adc.c | capture_tone.c) ------------------------ */

int capture_start(void);		/* record START, synchronous: 0 or error code */
void capture_stop(void);
int capture_apply_gains(void);		/* no-op until the capture path is set up */
const int16_t *capture_take(void);	/* next finished frame, NULL if none */

/* ---- playback backend (playback_dac.c | playback_null.c) --------------------- */

void playback_tick(void);		/* pump, every 10 ms while active */
bool playback_active(void);		/* still needs pump ticks */
int playback_apply_gains(void);		/* no-op until the playback path is set up */

/* ---- audio_pump.c ------------------------------------------------------------ */

void pump_init(void);			/* before any thread runs */
int32_t audio_pump_task(void *arg, int32_t unused);	/* XOS thread entry */
void pump_kick(void);			/* (re)start the 10 ms tick; any thread */

/* ---- modules/urpc (c62 port) ------------------------------------------------- */

uint32_t urpc_mbox_server_withdrawn(void);	/* withdrawn messages | bit 31: AP lost */

#endif /* AUDIO_FW_H */
