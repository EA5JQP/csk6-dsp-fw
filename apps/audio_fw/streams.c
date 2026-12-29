/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * ICStreams to the ARM and the frame-level data path.
 *
 * OpenRTX's StreamManager connects to three ICStreams by ID:
 *   0  playback, ARM produces, DSP consumes   track 0
 *   1  playback                               track 1
 *   3  capture,  DSP produces, ARM consumes   the record
 * Each carries 10 ms frames in its stream's format (struct stream_format)
 * through a STREAM_FIFO_FRAMES deep FIFO in shared SRAM. The LSF server owns
 * the FIFO protocol: indices in the shared ICStreamShare, plus one URPC
 * message per committed frame to wake the other side. A track or record sets
 * its stream's format when it is created / opened; its codec channels are
 * resampled to or from 48 kHz on the way (resampler.c).
 *
 * Only the pump thread calls the data-path functions here, so the stream
 * objects need no locking.
 */
#include <string.h>

#include "audio_fw.h"
#ifdef AUDIO_FW_AA
#include "aa_fw.h"
#endif
#include "diag.h"
#include "resampler.h"

/* ---- stream objects ---------------------------------------------------------- */

#define STREAM_PLAYBACK_ID   0	/* track t uses STREAM_PLAYBACK_ID + t */
#define STREAM_CAPTURE_ID    3
/* Room for the largest stream format: the codec's. */
#define STREAM_FIFO_BYTES    (STREAM_FIFO_FRAMES * CODEC_FRAME_BYTES)

const struct stream_format codec_format = {
	.rate = CODEC_RATE,
	.channels = STREAM_STEREO,
};

/* Same address on both cores: apAddrOffset 0. */
SHARE_SRAM static uint8_t s_fifo_playback[TRACK_COUNT][STREAM_FIFO_BYTES];
SHARE_SRAM static uint8_t s_fifo_capture[STREAM_FIFO_BYTES];

static ICStream s_playback[TRACK_COUNT], s_capture;

unsigned int
stream_channel_count(const struct stream_format *f)
{
	return (f->channels & STREAM_LEFT ? 1 : 0) + (f->channels & STREAM_RIGHT ? 1 : 0);
}

unsigned int
stream_frame_samples(const struct stream_format *f)
{
	return f->rate / 1000 * FRAME_MS;
}

bool
stream_format_supported(const struct stream_format *f)
{
	return f->rate != 0 && CODEC_RATE % f->rate == 0 &&
	       resampler_factor_supported(CODEC_RATE / f->rate) && stream_channel_count(f) > 0;
}

/* Layout of a stream in format f: STREAM_FIFO_FRAMES frames of FRAME_MS. */
static ICStream_Config
stream_config(const struct stream_format *f, int mode)
{
	ICStream_Config cfg = {
		.mode = mode,
		.cellSize = SAMPLE_BYTES,
		.channelCount = stream_channel_count(f),
		.sampleCountPerFrame = stream_frame_samples(f),
		.frameCount_In = 1,
		.frameCount_Out = 1,
		.frameCount_InternalBuf = STREAM_FIFO_FRAMES,
		.apAddrOffset = 0,
	};
	return cfg;
}

static size_t
stream_fifo_bytes(const ICStream_Config *cfg)
{
	return STREAM_FIFO_FRAMES * cfg->sampleCountPerFrame * cfg->channelCount * SAMPLE_BYTES;
}

static bool
stream_create(ICStream *obj, int id, uint8_t *fifo, int mode)
{
	ICStream_Config cfg = stream_config(&codec_format, mode);

	if (ICStream_ctor(obj, &cfg, id, fifo, stream_fifo_bytes(&cfg), mode) == NULL)
		return false;
	/* The ARM reads the share block straight from memory. */
	xthal_dcache_region_writeback(obj->share, sizeof(struct ICStreamShare));
	return true;
}

/*
 * Give an idle stream a new layout. ICStream_detach() returns this side's
 * frames and semaphore to the empty state; ICStream_reconfig() rewrites the
 * shared layout and resets the FIFO, and the ARM reloads it when it opens its
 * side (csk6_codec.c, refreshStreamLayout()).
 */
static void
stream_relayout(ICStream *obj, uint8_t *fifo, const struct stream_format *f)
{
	ICStream_Config cfg = stream_config(f, obj->mode);

	ICStream_detach(obj);
	ICStream_reconfig(obj, &cfg, fifo, stream_fifo_bytes(&cfg));
}

int
streams_create(void)
{
	for (unsigned int t = 0; t < TRACK_COUNT; t++)
		if (!stream_create(&s_playback[t], STREAM_PLAYBACK_ID + (int)t, s_fifo_playback[t],
				   ICSTREAM_MODE_CONSUMER))
			return -1;
	if (!stream_create(&s_capture, STREAM_CAPTURE_ID, s_fifo_capture, ICSTREAM_MODE_PRODUCER))
		return -1;
	return 0;
}

/* Blocks until the ARM's StreamManager_connect() has synced all three. */
void
streams_wait_connected(void)
{
	for (unsigned int t = 0; t < TRACK_COUNT; t++)
		ICStream_Consumer_syncWithProducer(&s_playback[t]);
	ICStream_Producer_syncWithConsumer(&s_capture);
}

/* ---- capture: codec -> ARM ------------------------------------------------- */

static struct stream_format s_cap_format;
static struct resampler s_cap_rs[CODEC_CHANNELS];	/* per codec channel recorded */
static uint32_t s_cap_frames, s_cap_drops;

/*
 * Set the record's format, one that stream_format_supported() accepts. The
 * service thread calls it while the record doesn't run (g_af.record_running
 * false). The pump, the only other user of the capture state, may preempt it
 * at any point, but only calls capture_stream_put() while the record runs.
 */
void
capture_stream_open(const struct stream_format *f)
{
	for (unsigned int ch = 0; ch < CODEC_CHANNELS; ch++)
		resampler_init(&s_cap_rs[ch], RESAMPLER_DECIMATE, CODEC_RATE / f->rate);
	s_cap_format = *f;
	stream_relayout(&s_capture, s_fifo_capture, f);
}

void
capture_stream_reset(void)
{
	for (unsigned int ch = 0; ch < CODEC_CHANNELS; ch++)
		resampler_reset(&s_cap_rs[ch]);
}

/* Hand one codec frame to the ARM in the record's format. */
bool
capture_stream_put(const int16_t *frame)
{
	ICStream *s = &s_capture;
	const unsigned int count = stream_channel_count(&s_cap_format);
	unsigned int k = 0;
	void *slot;

	/*
	 * Room for a frame needs both: a free slot by the shared indices, and a
	 * token in the empty-frame semaphore, which releaseFrame() consumes and
	 * asserts on. The semaphore trails the indices (the ARM advances its
	 * index first, then sends the message that posts the token).
	 */
	ICStream_Producer_fetchRemote(s);
	if (xos_sem_test(&s->sema_producerEmptyFrames) <= 0 || ICStream_Producer_isFull(s) ||
	    ICStream_Producer_acquireFrame(s, &slot) != IC_OK) {
		diag_set(DW_CAP_DROPS, ++s_cap_drops);
		return false;
	}
	/* Each recorded codec channel, resampled, into its place in the interleaved frame. */
	for (unsigned int ch = 0; ch < CODEC_CHANNELS; ch++)
		if (s_cap_format.channels & 1u << ch)
			resampler_decimate(&s_cap_rs[ch], frame + ch, CODEC_CHANNELS, CODEC_FRAME_SAMPLES,
					   (int16_t *)slot + k++, count);
	ICStream_Producer_releaseFrame(s, slot);	/* writes the frame back from the cache */
	ICStream_Producer_commitRemote(s);		/* publishes the index, wakes the ARM */
	diag_set(DW_CAP_FRAMES, ++s_cap_frames);
	return true;
}

/* ---- playback: ARM -> codec ------------------------------------------------ */

/*
 * Each track feeds its own codec channels (struct stream_format) from its own
 * ICStream, upsampled to 48 kHz; channels no running track covers are silent.
 *
 * A track's format, resamplers and ICStream layout are set by the service
 * thread before the track is marked alive (playback_stream_open()). The pump
 * has the higher priority and may preempt that at any point, so it leaves a
 * track that is not alive alone: no access to its state or its ICStream.
 */
struct track_playback {
	struct stream_format format;
	struct resampler rs[CODEC_CHANNELS];	/* per codec channel played */
	uint32_t flush_seen;		/* last g_af.track[].flush_seq acted upon */
	bool primed;			/* jitter buffer filled, frames flowing */
	bool underrun;			/* mirrors cblk->flowControlFlag */
};

static struct track_playback s_tracks[TRACK_COUNT];
static uint32_t s_play_frames, s_underruns, s_primes;	/* all tracks */

void
playback_stream_open(unsigned int track, const struct stream_format *f)
{
	struct track_playback *p = &s_tracks[track];

	for (unsigned int ch = 0; ch < CODEC_CHANNELS; ch++)
		resampler_init(&p->rs[ch], RESAMPLER_INTERPOLATE, CODEC_RATE / f->rate);
	p->format = *f;
	p->primed = false;
	p->underrun = true;	/* as the new control block's flowControlFlag */
	stream_relayout(&s_playback[track], s_fifo_playback[track], f);
}

static unsigned
playback_queued(unsigned int track)
{
	ICStream *s = &s_playback[track];

	ICStream_Consumer_fetchRemote(s);
	return (unsigned)ICStream_Consumer_availSampleCount(s) /
	       stream_frame_samples(&s_tracks[track].format);
}

static inline int16_t
sat16(int32_t v)
{
	return v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : (int16_t)v;
}

/* Track volume times master volume, per channel, 4.12 fixed point. */
static uint32_t
effective_volume_q12(unsigned int track)
{
	uint32_t vol = af_track_volume_q12(track);
	int32_t master = g_af.master_volume_q12;
	uint32_t l = vol >> 16, r = vol & 0xFFFFu;

	if (master != 1 << 12) {
		l = (uint32_t)(((uint64_t)l * (uint32_t)master) >> 12);
		r = (uint32_t)(((uint64_t)r * (uint32_t)master) >> 12);
		l = l > 0xFFFFu ? 0xFFFFu : l;
		r = r > 0xFFFFu ? 0xFFFFu : r;
	}
	return l << 16 | r;
}

/*
 * Take one frame of a track from the ARM into its channels of the codec frame
 * dst (NULL: drop it), upsampled, with the channel's volume: the left
 * component of volumeLR for codec channel 0, the right one for channel 1.
 */
static bool
playback_pop(unsigned int track, int16_t *dst, bool mute)
{
	struct track_playback *p = &s_tracks[track];
	ICStream *s = &s_playback[track];
	void *src;

	ICStream_Consumer_fetchRemote(s);
	if (ICStream_Consumer_isEmpty(s) || ICStream_Consumer_acquireFrame(s, &src) != IC_OK)
		return false;

	if (dst != NULL) {
		const unsigned int count = stream_channel_count(&p->format);
		const size_t samples = stream_frame_samples(&p->format);
		uint32_t vol = effective_volume_q12(track);
		unsigned int k = 0;

		diag_set(DW_DAC_VOLUME, vol);
		for (unsigned int ch = 0; ch < CODEC_CHANNELS; ch++) {
			if (!(p->format.channels & 1u << ch))
				continue;
			int16_t *out = dst + ch;
			int32_t v = (int32_t)(ch == 0 ? vol >> 16 : vol & 0xFFFFu);

			resampler_interpolate(&p->rs[ch], (const int16_t *)src + k++, count, samples,
					      out, CODEC_CHANNELS);
#ifdef AUDIO_FW_AA
			if (ch == 0)	/* the speaker */
				aa_fw_rx(dst);
#endif
			if (mute)
				v = 0;
			if (v != 1 << 12)
				for (int i = 0; i < CODEC_FRAME_SAMPLES; i++)
					out[CODEC_CHANNELS * i] =
						sat16((out[CODEC_CHANNELS * i] * v) >> 12);
		}
	}
	ICStream_Consumer_releaseFrame(s, src);	/* drops the frame from the cache */
	ICStream_Consumer_commitRemote(s);	/* publishes the index, wakes the ARM */
	diag_set(DW_PLAY_FRAMES, ++s_play_frames);
	return true;
}

static void
set_underrun(unsigned int track, bool underrun)
{
	struct track_playback *p = &s_tracks[track];

	if (underrun != p->underrun) {
		p->underrun = underrun;
		af_track_set_underrun(track, underrun);
	}
}

/*
 * One track's next 10 ms, into its channels of frame (already silent).
 *
 * Jitter buffer: after a track start, a flush and every underrun, frames are
 * only taken once PLAYBACK_PRIME_FRAMES are queued. OpenRTX writes frames on
 * its own clock; the slack absorbs its scheduling jitter, and an underrun
 * (its clock slower than the DAC's crystal) costs one silent frame plus a
 * refill instead of a run of single-frame gaps.
 */
static void
track_render(unsigned int track, int16_t *frame)
{
	struct track_playback *p = &s_tracks[track];
	const struct af_track *t = &g_af.track[track];

	if (!t->alive)		/* possibly being set up: see above */
		return;

	if (t->flush_seq != p->flush_seen || !t->running) {
		p->flush_seen = t->flush_seq;
		/* Bounded: at most what the FIFO can hold. */
		for (int i = 0; i < STREAM_FIFO_FRAMES && playback_pop(track, NULL, true); i++)
			;
		p->primed = false;
		return;
	}

	if (!p->primed) {
		if (playback_queued(track) < PLAYBACK_PRIME_FRAMES)
			return;
		/* After a start, a flush or an underrun: no history from before. */
		for (unsigned int ch = 0; ch < CODEC_CHANNELS; ch++)
			resampler_reset(&p->rs[ch]);
#ifdef AUDIO_FW_AA
		if (p->format.channels & STREAM_LEFT)
			aa_fw_rx_restart();
#endif
		p->primed = true;
		diag_set(DW_PLAY_PRIMES, ++s_primes);
	}

	if (playback_pop(track, frame, t->muted || g_af.master_mute)) {
		set_underrun(track, false);
	} else {
		p->primed = false;
		set_underrun(track, true);
		diag_set(DW_PLAY_UNDERRUNS, ++s_underruns);
	}
}

/*
 * Produce the next 10 ms of playback into `frame` (NULL: consume at the same
 * pace, output discarded). Called once per frame period by the backend that
 * owns the output clock.
 */
void
playback_render(int16_t *frame)
{
	if (frame != NULL)
		memset(frame, 0, CODEC_FRAME_BYTES);
	for (unsigned int t = 0; t < TRACK_COUNT; t++)
		track_render(t, frame);
}
