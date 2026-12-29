/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Binder services of ListenAI's audio framework ("af"), DSP side, as OpenRTX's
 * c62 audio client uses them. Wire format: af_proto.h.
 *
 *   ServiceManager      getService(123: AudioFlinger | 234: AudioPolicy)
 *   AudioFlinger        createTrack, openRecord, set/getParameters,
 *                       (set)MasterVolume, (set)MasterMute
 *   AudioPolicyService  getOutput, getInput (start/stop/release are local
 *                       stubs in the client, answered anyway)
 *   AudioTrack          getCblk, start, stop, flush, mute, pause, unref
 *   AudioRecord         getCblk, start, stop, unref
 *
 * The model is minimal: up to two tracks (TRACK_COUNT) and one record, all
 * 16-bit. getOutput() and getInput() pick the codec channels from the channel
 * mask: a handle each for the left channel (speaker / microphone), the right
 * one (BK4819 TX / RX) and both. createTrack() and openRecord() then set the
 * rate: 8, 16, 24 or 48 kHz, resampled here (streams.c). A track on codec
 * channels another live track uses replaces it. Other function IDs are
 * answered with AF_INVALID_OPERATION.
 *
 * Transport: each call is an LSF property set. The RPC thread posts it to
 * af_service_task() (LSF_PROPERTY_CONTEXT_TASK), which runs the handler and
 * may block. The handler's int return value is what the client's lsf_set()
 * returns, and the client reads it as a pointer to its _RETS struct: so every
 * reply is allocated from g_pAllocator (shared pool, CP allocates, AP frees),
 * written back from the cache, and its address returned.
 */
#include <string.h>

#include "audio_fw.h"
#include "af_proto.h"
#include "diag.h"

#include "ic_allocator.h"
#include "lsf.h"
#include "xos_msgq.h"

extern IC_Allocator *g_pAllocator;	/* LSF server, lsf.c */

struct af_state g_af = {
	.master_volume_q12 = 1 << 12,
	.sampling_rate = CODEC_RATE,
#ifdef AUDIO_FW_AA
	.aa_enable = 1,
	.aa_ns_rx = 3,
#endif
};

/* Handles: 1-2 both codec channels, 3 left, 4 right. */
#define AF_OUTPUT_HANDLE       1	/* both codec channels */
#define AF_INPUT_HANDLE        2	/* both codec channels */
#define AF_LEFT_HANDLE         3	/* speaker / microphone */
#define AF_RIGHT_HANDLE        4	/* BK4819 TX / RX */
#define AF_OBJECT_IFACE        1	/* interface ID of track 0 and of the record */

#define AF_BINDER(property, iface) BINDER_U32(PROPERTY_GROUP_ID_AUDIOFLINGER, (property), (iface))
#define FLINGER_BINDER   AF_BINDER(IAUDIOFLINGER_PROPERTY, 0)
#define POLICY_BINDER    AF_BINDER(IAUDIOPOLICYSERVICE_PROPERTY, 0)
#define TRACK_BINDER(t)  AF_BINDER(IAUDIOTRACK_PROPERTY, AF_OBJECT_IFACE + (t))
#define RECORD_BINDER    AF_BINDER(IAUDIORECORD_PROPERTY, AF_OBJECT_IFACE)

/*
 * Control blocks: the client dereferences the returned pointer directly, so
 * they live in shared SRAM. One cache line per field: the ARM writes some
 * (out, volumeLR, bufferTimeoutMs, waitTimeMs), the DSP others, and each side
 * only ever writes back its own lines.
 */
SHARE_SRAM static audio_track_cblk_t s_track_cblk[TRACK_COUNT];
SHARE_SRAM static audio_track_cblk_t s_record_cblk;

static struct stream_format s_track_format[TRACK_COUNT];	/* of the live tracks */

static uint32_t s_rpc_count, s_param_calls;

static void
publish_state(void)
{
	uint32_t s = (g_af.record_running ? DS_RECORD_RUNNING : 0) |
		     (g_af.record_alive ? DS_RECORD_ALIVE : 0);

	for (unsigned int t = 0; t < TRACK_COUNT; t++)
		s |= (g_af.track[t].running ? DS_TRACK_RUNNING << DS_TRACK_SHIFT * t : 0) |
		     (g_af.track[t].alive ? DS_TRACK_ALIVE << DS_TRACK_SHIFT * t : 0);
	diag_set(DW_STATE, s);
}

/* ---- replies ------------------------------------------------------------------ */

/* A zeroed reply of `size` bytes in the shared pool; NULL if the pool is full. */
static void *
reply_alloc(size_t size)
{
	void *p = IC_Allocator_alloc(g_pAllocator, size);

	if (p != NULL)
		memset(p, 0, size);
	return p;
}

/* Hand a filled reply to the client: write it back, return its address.
 * A NULL reply (pool exhausted) is returned as 0. */
static int
reply_send(void *p, size_t size)
{
	if (p == NULL)
		return 0;
	IC_Sharemem_updateAndDetach(p, size);
	return (int)p;
}

static int
reply_status(int status)
{
	struct af_status_rets *r = reply_alloc(sizeof(*r));

	diag_set(DW_RPC_RESULT, (uint32_t)status);
	if (r != NULL)
		r->status = status;
	return reply_send(r, sizeof(*r));
}

/* Replies whose only field is a 32-bit value (a handle or a pointer). */
static int
reply_u32(uint32_t value)
{
	uint32_t *r = reply_alloc(sizeof(*r));

	diag_set(DW_RPC_RESULT, value);
	if (r != NULL)
		*r = value;
	return reply_send(r, sizeof(*r));
}

static int
reply_binder(int status, uint32_t binder)
{
	struct af_binder_rets *r = reply_alloc(sizeof(*r));

	diag_set(DW_RPC_RESULT, binder);
	if (r != NULL) {
		r->status = status;
		r->binder = binder;
	}
	return reply_send(r, sizeof(*r));
}

/* ---- key=value parameters ------------------------------------------------------
 * setParameters("k=v;k=v") with integer values; known keys are stored, unknown
 * keys ignored. getParameters("k;k") answers "k=v;k=v" for the known ones.
 */

static volatile int32_t *
param_slot(const char *key, size_t len)
{
	static const struct {
		const char *name;
		volatile int32_t *slot;
	} keys[] = {
		{ "samplingRate",         &g_af.sampling_rate },
		{ "channels",             &g_af.in_channels },
		{ "ADC_PDM_GAIN_A_LEFT",  &g_af.adc_gain_a[0] },
		{ "ADC_PDM_GAIN_D_LEFT",  &g_af.adc_gain_d[0] },
		{ "ADC_PDM_GAIN_A_RIGHT", &g_af.adc_gain_a[1] },
		{ "ADC_PDM_GAIN_D_RIGHT", &g_af.adc_gain_d[1] },
		{ "DAC_GAIN_A_LEFT",      &g_af.dac_gain_a[0] },
		{ "DAC_GAIN_D_LEFT",      &g_af.dac_gain_d[0] },
		{ "DAC_GAIN_A_RIGHT",     &g_af.dac_gain_a[1] },
		{ "DAC_GAIN_D_RIGHT",     &g_af.dac_gain_d[1] },
#ifdef AUDIO_FW_AA
		{ "aa_enable",            &g_af.aa_enable },
		{ "aa_ns_rx",             &g_af.aa_ns_rx },
		{ "aa_ns_rx_gain",        &g_af.aa_ns_rx_gain },
#endif
	};

	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		if (strlen(keys[i].name) == len && memcmp(keys[i].name, key, len) == 0)
			return keys[i].slot;
	return NULL;
}

static bool
parse_int(const char *s, size_t len, int32_t *out)
{
	size_t i = 0;
	bool negative = false;
	int32_t v = 0;

	if (len > 0 && (s[0] == '-' || s[0] == '+')) {
		negative = s[0] == '-';
		i = 1;
	}
	if (i == len || len - i > 9)	/* at most 9 digits: no overflow */
		return false;
	for (; i < len; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		v = v * 10 + (s[i] - '0');
	}
	*out = negative ? -v : v;
	return true;
}

static int
params_set(const char *s, size_t len)
{
	int status = AF_NO_ERROR;

	for (size_t pos = 0; pos < len;) {
		size_t end = pos, eq;

		while (end < len && s[end] != ';')
			end++;
		for (eq = pos; eq < end && s[eq] != '='; eq++)
			;
		if (eq < end) {
			volatile int32_t *slot = param_slot(&s[pos], eq - pos);
			int32_t v;

			if (slot != NULL) {
				if (parse_int(&s[eq + 1], end - eq - 1, &v))
					*slot = v;
				else
					status = AF_BAD_VALUE;
			}
		}
		pos = end + 1;
	}
	diag_set(DW_RATE, (uint32_t)g_af.sampling_rate);
	diag_set(DW_CHANNELS, (uint32_t)g_af.in_channels);
	return status;
}

static size_t
format_int(char *dst, int32_t v)
{
	char digits[11];
	size_t n = 0, len = 0;
	uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;

	do {
		digits[n++] = (char)('0' + u % 10);
		u /= 10;
	} while (u != 0);
	if (v < 0)
		dst[len++] = '-';
	while (n > 0)
		dst[len++] = digits[--n];
	return len;
}

static int
params_get(const char *keys, size_t len)
{
	char out[256];
	size_t out_len = 0;

	for (size_t pos = 0; pos < len;) {
		size_t end = pos;

		while (end < len && keys[end] != ';')
			end++;
		size_t key_len = end - pos;
		volatile int32_t *slot = param_slot(&keys[pos], key_len);

		/* key, '=', up to 11 characters of value, ';' */
		if (slot != NULL && out_len + key_len + 13 <= sizeof(out)) {
			if (out_len > 0)
				out[out_len++] = ';';
			memcpy(&out[out_len], &keys[pos], key_len);
			out_len += key_len;
			out[out_len++] = '=';
			out_len += format_int(&out[out_len], *slot);
		}
		pos = end + 1;
	}

	size_t size = sizeof(struct af_getParameters_rets) + out_len;
	struct af_getParameters_rets *r = reply_alloc(size);

	if (r != NULL) {
		r->keyValuePairs_bytes = out_len;
		memcpy(r + 1, out, out_len);
	}
	diag_set(DW_RPC_RESULT, out_len);
	return reply_send(r, size);
}

/* ---- control blocks ------------------------------------------------------------ */

/* frame_count: samples per channel in the client's buffer; stream_id:
 * index among the client's output (or input) ICStreams. */
static void
cblk_init(audio_track_cblk_t *c, const struct stream_format *f, uint32_t frame_count,
	  int stream_id, uint8_t out)
{
	memset(c, 0, sizeof(*c));
	c->frameCount = frame_count;
	c->streamID = stream_id;
	c->loopStart = UINT32_MAX;
	c->loopEnd = UINT32_MAX;
	c->volumeLR = 1u << 12 << 16 | 1u << 12;	/* unity, 4.12 */
	c->sampleRate = f->rate;
	c->frameSize = stream_channel_count(f) * SAMPLE_BYTES;
	c->channels = stream_channel_count(f);
	c->flowControlFlag = 1;
	c->out = out;
	c->bufferTimeoutMs = MAX_STARTUP_TIMEOUT_MS;
	xthal_dcache_region_writeback(c, sizeof(*c));
}

uint32_t
af_track_volume_q12(unsigned int track)
{
	audio_track_cblk_t *c = &s_track_cblk[track];

	/* Written by the ARM (AudioTrack_setVolume): drop the cached copy first. */
	xthal_dcache_region_invalidate((void *)&c->volumeLR, IC_MAX_DCACHE_LINESIZE);
	return c->volumeLR;
}

void
af_track_set_underrun(unsigned int track, bool underrun)
{
	audio_track_cblk_t *c = &s_track_cblk[track];

	c->flowControlFlag = underrun ? 1 : 0;
	xthal_dcache_region_writeback(&c->flowControlFlag, IC_MAX_DCACHE_LINESIZE);
}

/* ---- ServiceManager ---------------------------------------------------------- */

static int
service_manager_call(const struct af_call_hdr *h, size_t size)
{
	const struct sm_getService_args *a = (const void *)h;

	if (h->funcID != ISERVICEMANAGER_GETSERVICE || size < sizeof(*a))
		return reply_binder(AF_INVALID_OPERATION, BINDER_INVALID_PORT);
	switch (a->name) {
	case AUDIOFLINGER_SERVICENAME:       return reply_binder(AF_NO_ERROR, FLINGER_BINDER);
	case AUDIOPOLICYSERVICE_SERVICENAME: return reply_binder(AF_NO_ERROR, POLICY_BINDER);
	default:                             return reply_binder(AF_NAME_NOT_FOUND, BINDER_INVALID_PORT);
	}
}

/* ---- AudioFlinger -------------------------------------------------------------- */

/* getOutput() / getInput(): the handle for the codec channels in a channel
 * mask (the left and right bits have the same values for both). */
static uint32_t
channel_handle(uint32_t mask, uint32_t both)
{
	switch (mask & (AF_CHANNEL_IN_LEFT | AF_CHANNEL_IN_RIGHT)) {
	case AF_CHANNEL_IN_LEFT:  return AF_LEFT_HANDLE;
	case AF_CHANNEL_IN_RIGHT: return AF_RIGHT_HANDLE;
	default:                  return both;
	}
}

/* The codec channels of a handle, 0 if it is not one of `both`, left, right. */
static enum stream_channels
handle_channels(int handle, int both)
{
	if (handle == both)
		return STREAM_STEREO;
	if (handle == AF_LEFT_HANDLE)
		return STREAM_LEFT;
	if (handle == AF_RIGHT_HANDLE)
		return STREAM_RIGHT;
	return 0;
}

/* Release a track: what unref does, also used when a new track replaces it. */
static void
track_release(unsigned int t)
{
	g_af.track[t].running = false;
	g_af.track[t].flush_seq++;
	g_af.track[t].alive = false;
}

static int
create_track(const struct af_createTrack_args *a)
{
	/*
	 * sharedBuffer is not checked: AudioTrack_createTrack() forwards its own
	 * `void **sharedBuffer` parameter, the address of a local, never NULL.
	 */
	const struct stream_format f = {
		.rate = a->sampleRate,
		.channels = handle_channels(a->output, AF_OUTPUT_HANDLE),
	};

	if (f.channels == 0 || !stream_format_supported(&f) ||
	    a->channelCount != (int)stream_channel_count(&f))
		return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);

	/*
	 * Tracks on the same codec channels are replaced, as ListenAI's firmware
	 * replaced its single track: a client that restarted without releasing
	 * its tracks gets them back. The new track takes the first free slot.
	 */
	unsigned int slot = TRACK_COUNT;

	for (unsigned int t = 0; t < TRACK_COUNT; t++) {
		if (g_af.track[t].alive && (s_track_format[t].channels & f.channels))
			track_release(t);
		if (!g_af.track[t].alive && slot == TRACK_COUNT)
			slot = t;
	}
	if (slot == TRACK_COUNT)	/* cannot happen: two live tracks cover both channels */
		return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);

	struct af_track *t = &g_af.track[slot];

	t->muted = false;
	s_track_format[slot] = f;
	playback_stream_open(slot, &f);
	diag_set(slot == 0 ? DW_TRACK0_FORMAT : DW_TRACK1_FORMAT,
		 f.rate | (uint32_t)f.channels << 24);
	/* The client's buffer is the stream FIFO. */
	cblk_init(&s_track_cblk[slot], &f, stream_frame_samples(&f) * STREAM_FIFO_FRAMES,
		  (int)slot, 1);
	t->alive = true;	/* last: from now on the pump plays it (streams.c) */
	publish_state();
	return reply_binder(AF_NO_ERROR, TRACK_BINDER(slot));
}

static int
open_record(const struct af_openRecord_args *a)
{
	struct stream_format f = {
		.rate = a->sampleRate,
		.channels = handle_channels(a->input, AF_INPUT_HANDLE),
	};

	if (f.channels == 0)
		return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);

	/*
	 * A stereo record may ask for one channel: the client then receives
	 * stereo frames and picks its channels, as with ListenAI's firmware.
	 */
	const int channels = (int)stream_channel_count(&f);
	const int samples = (int)stream_frame_samples(&f);

	if (!stream_format_supported(&f) || a->channelCount < 1 || a->channelCount > channels ||
	    (a->frameCount != 0 && a->frameCount != samples))
		return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);

	g_af.record_running = false;
	capture_stop();
	capture_stream_open(&f);
	diag_set(DW_RECORD_FORMAT, f.rate | (uint32_t)f.channels << 24);
	g_af.record_alive = true;
	cblk_init(&s_record_cblk, &f, samples, 0, 0);
	publish_state();
	return reply_binder(AF_NO_ERROR, RECORD_BINDER);
}

static int
set_parameters(const struct af_setParameters_args *a, size_t size)
{
	if (size < sizeof(*a) || size - sizeof(*a) < a->keyValuePairs_bytes)
		return reply_status(AF_BAD_VALUE);
	diag_set(DW_PARAM_COUNT, ++s_param_calls);

	int status = params_set((const char *)(a + 1), a->keyValuePairs_bytes);

	/* Gains take effect at once; before setup the backends apply them later. */
	if (status == AF_NO_ERROR && (capture_apply_gains() != 0 || playback_apply_gains() != 0))
		status = AF_INVALID_OPERATION;
	return reply_status(status);
}

static int32_t
volume_to_q12(float volume)
{
	if (!(volume > 0.0f))	/* also NaN */
		return 0;
	if (volume > 16.0f)
		return 16 << 12;
	return (int32_t)(volume * (1 << 12) + 0.5f);
}

static int
flinger_call(const struct af_call_hdr *h, size_t size)
{
	switch (h->funcID) {
	case IAUDIOFLINGER_CREATE_TRACK:
		if (size < sizeof(struct af_createTrack_args))
			return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);
		return create_track((const void *)h);

	case IAUDIOFLINGER_OPEN_RECORD:
		if (size < sizeof(struct af_openRecord_args))
			return reply_binder(AF_BAD_VALUE, BINDER_INVALID_PORT);
		return open_record((const void *)h);

	case IAUDIOFLINGER_SET_PARAMETERS:
		return set_parameters((const void *)h, size);

	case IAUDIOFLINGER_GET_PARAMETERS: {
		const struct af_getParameters_args *a = (const void *)h;

		if (size < sizeof(*a) || size - sizeof(*a) < a->keys_bytes)
			return params_get("", 0);
		return params_get((const char *)(a + 1), a->keys_bytes);
	}

	case IAUDIOFLINGER_SET_MASTER_VOLUME:
		if (size < sizeof(struct af_setMasterVolume_args))
			return reply_status(AF_BAD_VALUE);
		g_af.master_volume_q12 = volume_to_q12(((const struct af_setMasterVolume_args *)h)->volume);
		return reply_status(AF_NO_ERROR);

	case IAUDIOFLINGER_MASTER_VOLUME: {
		struct af_masterVolume_rets *r = reply_alloc(sizeof(*r));

		if (r != NULL)
			r->volume = (float)g_af.master_volume_q12 / (1 << 12);
		return reply_send(r, sizeof(*r));
	}

	case IAUDIOFLINGER_SET_MASTER_MUTE:
		if (size < sizeof(struct af_setMasterMute_args))
			return reply_status(AF_BAD_VALUE);
		g_af.master_mute = ((const struct af_setMasterMute_args *)h)->mute;
		return reply_status(AF_NO_ERROR);

	case IAUDIOFLINGER_MASTER_MUTE: {
		struct af_masterMute_rets *r = reply_alloc(sizeof(*r));

		if (r != NULL)
			r->mute = g_af.master_mute;
		return reply_send(r, sizeof(*r));
	}

	default:
		return reply_status(AF_INVALID_OPERATION);
	}
}

/* ---- AudioPolicyService --------------------------------------------------------- */

static int
policy_call(const struct af_call_hdr *h, size_t size)
{
	switch (h->funcID) {
	case IAUDIOPOLICYSERVICE_GETOUTPUT:
		/* 0 means "no output". Also asked for each rate/count/latency query. */
		if (size < sizeof(struct aps_getOutput_args))
			return reply_u32(0);
		return reply_u32(channel_handle(((const struct aps_getOutput_args *)h)->channels,
						AF_OUTPUT_HANDLE));
	case IAUDIOPOLICYSERVICE_GETINPUT:
		if (size < sizeof(struct aps_getInput_args))
			return reply_u32(0);
		return reply_u32(channel_handle(((const struct aps_getInput_args *)h)->channels,
						AF_INPUT_HANDLE));
	case IAUDIOPOLICYSERVICE_STARTOUTPUT:
	case IAUDIOPOLICYSERVICE_STOPOUTPUT:
	case IAUDIOPOLICYSERVICE_RELEASEOUTPUT:
	case IAUDIOPOLICYSERVICE_STARTINPUT:
	case IAUDIOPOLICYSERVICE_STOPINPUT:
	case IAUDIOPOLICYSERVICE_RELEASEINPUT:
		return reply_status(AF_NO_ERROR);
	default:
		return reply_status(AF_INVALID_OPERATION);
	}
}

/* ---- AudioTrack ------------------------------------------------------------------ */

static int
track_call(const struct af_call_hdr *h, size_t size)
{
	int status = AF_NO_ERROR;
	unsigned int slot = 0;

	while (slot < TRACK_COUNT && h->target_binder != TRACK_BINDER(slot))
		slot++;
	if (slot == TRACK_COUNT || !g_af.track[slot].alive)
		return h->funcID == IAUDIOTRACK_GET_CBLK ? reply_u32(0)
							 : reply_status(AF_INVALID_OPERATION);

	struct af_track *t = &g_af.track[slot];

	switch (h->funcID) {
	case IAUDIOTRACK_GET_CBLK:
		return reply_u32((uint32_t)&s_track_cblk[slot]);
	case IAUDIOTRACK_START:
		t->running = true;
		pump_kick();		/* the pump starts the DAC on its next tick */
		break;
	case IAUDIOTRACK_STOP:
	case IAUDIOTRACK_PAUSE:
		t->running = false;
		break;
	case IAUDIOTRACK_FLUSH:
		t->flush_seq++;
		break;
	case IAUDIOTRACK_MUTE:
		if (size < sizeof(struct track_mute_args))
			status = AF_BAD_VALUE;
		else
			t->muted = ((const struct track_mute_args *)h)->bMute != 0;
		break;
	case IBINDER_FUNCID_UNREF:
		track_release(slot);
		break;
	default:
		status = AF_INVALID_OPERATION;
		break;
	}
	publish_state();
	return reply_status(status);
}

/* ---- AudioRecord ------------------------------------------------------------------ */

static int
record_call(const struct af_call_hdr *h)
{
	int status = AF_NO_ERROR;

	if (h->target_binder != RECORD_BINDER || !g_af.record_alive)
		return h->funcID == IAUDIORECORD_GET_CBLK ? reply_u32(0)
							  : reply_status(AF_INVALID_OPERATION);

	switch (h->funcID) {
	case IAUDIORECORD_GET_CBLK:
		return reply_u32((uint32_t)&s_record_cblk);
	case IAUDIORECORD_START:
		capture_stream_reset();
		/* Synchronous: OpenRTX accesses ADC01 as soon as this returns. */
		if (capture_start() != 0) {
			status = AF_NO_INIT;
			break;
		}
		g_af.record_running = true;
		pump_kick();
		break;
	case IAUDIORECORD_STOP:
		g_af.record_running = false;
		capture_stop();
		break;
	case IBINDER_FUNCID_UNREF:
		g_af.record_running = false;
		g_af.record_alive = false;
		capture_stop();
		break;
	default:
		status = AF_INVALID_OPERATION;
		break;
	}
	publish_state();
	return reply_status(status);
}

/* ---- dispatch ------------------------------------------------------------------- */

/* LsfProperty_OnSetFunc for all five properties. */
static int
on_property_set(int group_id, int property_id, LsfVariant *var)
{
	(void)group_id;

	if (var == NULL || var->variant_type != type_membuf || var->u.memBuf.pData == NULL ||
	    var->u.memBuf.size < sizeof(struct af_call_hdr))
		return reply_status(AF_BAD_VALUE);

	const struct af_call_hdr *h = var->u.memBuf.pData;
	size_t size = var->u.memBuf.size;

	diag_set(DW_RPC_COUNT, ++s_rpc_count);
	diag_set(DW_RPC_BINDER, h->target_binder);
	diag_set(DW_RPC_FUNC, (uint32_t)h->funcID);

	switch (property_id) {
	case ISERVICEMANAGER_PROPERTY:     return service_manager_call(h, size);
	case IAUDIOFLINGER_PROPERTY:       return flinger_call(h, size);
	case IAUDIOPOLICYSERVICE_PROPERTY: return policy_call(h, size);
	case IAUDIOTRACK_PROPERTY:         return track_call(h, size);
	case IAUDIORECORD_PROPERTY:        return record_call(h);
	default:                           return reply_status(AF_INVALID_OPERATION);
	}
}

/* ---- registration and service thread ----------------------------------------------- */

#define AF_PROPERTY_FLAGS (LSF_PROPERTY_FLAG_SYNC | LSF_PROPERTY_FLAG_SET_ONLY)

/* Must match audioflinger_property_defs[] on the ARM. */
static LsfPropertyConfig s_property_defs[AF_PROPERTY_COUNT] = {
	{ .property_id = ISERVICEMANAGER_PROPERTY,     .flag = AF_PROPERTY_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIOFLINGER_PROPERTY,       .flag = AF_PROPERTY_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIOTRACK_PROPERTY,         .flag = AF_PROPERTY_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIORECORD_PROPERTY,        .flag = AF_PROPERTY_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
	{ .property_id = IAUDIOPOLICYSERVICE_PROPERTY, .flag = AF_PROPERTY_FLAGS, .type = LSF_PROPERTY_TYPE_BUF },
};

/* Calls are synchronous on the ARM side, so one or two are ever queued. */
#define SERVICE_QUEUE_LEN 8
XOS_MSGQ_ALLOC(s_service_queue, SERVICE_QUEUE_LEN, sizeof(LsfMsg));

int
af_service_init(void)
{
	for (unsigned w = 0; w < DW_COUNT; w++)
		diag_set((enum diag_word)w, 0);

	if (xos_msgq_create(s_service_queue, SERVICE_QUEUE_LEN, sizeof(LsfMsg), 0) != XOS_OK)
		return -1;
	if (lsf_export_properties(PROPERTY_GROUP_ID_AUDIOFLINGER, s_property_defs,
				  AF_PROPERTY_COUNT) != 0)
		return -1;
	for (int id = 0; id < AF_PROPERTY_COUNT; id++)
		lsf_register(PROPERTY_GROUP_ID_AUDIOFLINGER, id, on_property_set, NULL,
			     LSF_PROPERTY_CONTEXT_TASK, s_service_queue);
	return 0;
}

int32_t
af_service_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;

	for (;;) {
		LsfMsg msg;

		if (xos_msgq_get(s_service_queue, (uint32_t *)&msg) == XOS_OK)
			lsf_defaultMsgProc(&msg);
	}
	return 0;
}
