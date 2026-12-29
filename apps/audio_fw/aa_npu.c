/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/* Noise suppression, network side: see aa_npu.h. */
#include <math.h>
#include <string.h>

#include "aa_npu.h"

#include "thinker/thinker.h"
#include "thinker/thinker_status.h"

#define MAX_AREAS    16
#define MAX_STATES   4
#define STATE_BYTES  128

#define ERROR(step, detail) ((uint32_t)(step) << 16 | ((uint32_t)(detail) & 0xFFFFu))

struct state {
	tData in;
	int output;		/* index of the output with its next value */
	int shift;		/* output scale to input scale, power of two */
	size_t size;
	__attribute__((aligned(64))) int8_t value[STATE_BYTES];
};

static tExecHandle s_exec;
static tData s_x;
static float s_x_scale;
static int s_nstates, s_result;
static struct state s_state[MAX_STATES];
static __attribute__((aligned(64))) int8_t s_x_value[AA_NS_FEATURES];
static float s_sigmoid[256];		/* of the result's int8 values, + 128 */

static size_t
tensor_bytes(const tData *d)
{
	size_t n = d->dtype_ & 0xF;

	for (uint32_t i = 0; i < d->shape_.ndim_; i++)
		n *= d->shape_.dims_[i];
	return n;
}

/* Whether output "sK_out" is the next value of input "sK_in". */
static bool
same_state(const char *in, const char *out)
{
	const size_t n = strlen(in);

	return n > 3 && strlen(out) == n + 1 && memcmp(in, out, n - 3) == 0 &&
	       strcmp(in + n - 3, "_in") == 0 && strcmp(out + n - 3, "_out") == 0;
}

/* Give every memory area of the model its place. Constants meant for the NPU
 * are in the model itself, in PSRAM, which the NPU can't read: copy them. */
static uint32_t
place_areas(tMemory *area, int count, const struct aa_npu_memory *mem)
{
	size_t npu = 0, other = 0;

	for (int i = 0; i < count; i++) {
		const size_t size = ((size_t)area[i].size_ + 63) & ~(size_t)63;
		int8_t *place;

		if (area[i].dev_type_ == 2) {
			if (npu + size > mem->npu_size)
				return ERROR(3, size >> 10);
			place = mem->npu + npu;
			npu += size;
			if (area[i].dptr_ != 0)
				memcpy(place, (const void *)(uintptr_t)area[i].dptr_, area[i].size_);
		} else {
			if (area[i].dptr_ != 0)
				continue;
			if (other + size > mem->other_size)
				return ERROR(4, size >> 10);
			place = mem->other + other;
			other += size;
		}
		area[i].dptr_ = (addr_type)(uintptr_t)place;
	}
	return 0;
}

uint32_t
aa_npu_init(const int8_t *model, size_t size, const struct aa_npu_memory *mem)
{
	tMemory area[MAX_AREAS];
	tModelHandle handle;
	int32_t areas = 0;
	uint32_t error;
	tData out;
	int st;

	if ((st = tInitialize()) != T_SUCCESS)
		return ERROR(1, st);
	if ((st = tGetMemoryPlan(area, &areas, model, size)) != T_SUCCESS || areas > MAX_AREAS)
		return ERROR(2, st);
	if ((error = place_areas(area, areas, mem)) != 0)
		return error;
	if ((st = tModelInit(&handle, model, size, area, areas)) != T_SUCCESS)
		return ERROR(5, st);
	if ((st = tCreateExecutor(handle, &s_exec, area, areas)) != T_SUCCESS)
		return ERROR(6, st);

	const int inputs = tGetInputCount(handle), outputs = tGetOutputCount(handle);

	if (inputs < 1 || inputs - 1 > MAX_STATES || outputs != inputs)
		return ERROR(7, inputs << 8 | outputs);
	s_nstates = inputs - 1;
	if (tGetInputInfo(s_exec, 0, &s_x) != T_SUCCESS || tensor_bytes(&s_x) != sizeof(s_x_value))
		return ERROR(8, tensor_bytes(&s_x));
	s_x_scale = ldexpf(1.0f, (int)s_x.scale_);	/* scales are exponents of 2 */

	/* The packer may reorder outputs: match the states by name. */
	unsigned int used = 0;

	for (int k = 0; k < s_nstates; k++) {
		struct state *s = &s_state[k];
		int o = 0;

		while (o < outputs &&
		       !same_state(tGetInputName(handle, k + 1), tGetOutputName(handle, o)))
			o++;
		if (o == outputs || tGetInputInfo(s_exec, k + 1, &s->in) != T_SUCCESS)
			return ERROR(9, k);
		s->output = o;
		s->size = tensor_bytes(&s->in);
		if (s->size > STATE_BYTES)
			return ERROR(10, s->size);
		used |= 1u << o;
	}
	for (s_result = 0; used >> s_result & 1; s_result++)
		;
	aa_npu_reset();

	/* Output scales are known only after a run. */
	memset(s_x_value, 0, sizeof(s_x_value));
	s_x.dptr_ = s_x_value;
	if ((st = tSetInput(s_exec, 0, &s_x)) != T_SUCCESS)
		return ERROR(11, st);
	for (int k = 0; k < s_nstates; k++) {
		s_state[k].in.dptr_ = s_state[k].value;
		if ((st = tSetInput(s_exec, k + 1, &s_state[k].in)) != T_SUCCESS)
			return ERROR(11, st);
	}
	if ((st = tForward(s_exec)) != T_SUCCESS)
		return ERROR(12, st);
	for (int k = 0; k < s_nstates; k++) {
		if ((st = tGetOutput(s_exec, s_state[k].output, &out)) != T_SUCCESS ||
		    tensor_bytes(&out) != s_state[k].size)
			return ERROR(13, k);
		s_state[k].shift = (int)s_state[k].in.scale_ - (int)out.scale_;
	}
	if ((st = tGetOutput(s_exec, s_result, &out)) != T_SUCCESS || tensor_bytes(&out) != AA_NS_BANDS)
		return ERROR(14, tensor_bytes(&out));
	for (int v = -128; v < 128; v++)
		s_sigmoid[v + 128] = 1.0f / (1.0f + expf(-ldexpf((float)v, -(int)out.scale_)));
	return 0;
}

void
aa_npu_reset(void)
{
	for (int k = 0; k < s_nstates; k++)
		memset(s_state[k].value, 0, sizeof(s_state[k].value));
}

static inline int8_t
sat8(int32_t v)
{
	return v > 127 ? 127 : v < -128 ? -128 : (int8_t)v;
}

/* floor(v * scale + 0.5), saturated: as the network was trained */
static inline int8_t
quantize(float v)
{
	v += 0.5f;
	if (v >= 127.0f)
		return 127;
	if (v < -128.0f)
		return -128;
	const int32_t i = (int32_t)v;		/* towards zero */

	return (int8_t)((float)i > v ? i - 1 : i);
}

static void
state_update(struct state *s, const int8_t *next)
{
	if (s->shift == 0) {
		memcpy(s->value, next, s->size);
		return;
	}
	for (size_t i = 0; i < s->size; i++) {
		if (s->shift > 0)
			s->value[i] = sat8((int32_t)next[i] * (1 << s->shift));
		else
			s->value[i] = sat8((next[i] + (1 << (-s->shift - 1))) >> -s->shift);
	}
}

uint32_t
aa_npu_run(const float features[AA_NS_FEATURES], float gains[AA_NS_BANDS])
{
	tData out;
	int st;

	for (int i = 0; i < AA_NS_FEATURES; i++)
		s_x_value[i] = quantize(features[i] * s_x_scale);
	if ((st = tSetInput(s_exec, 0, &s_x)) != T_SUCCESS)
		return ERROR(20, st);
	for (int k = 0; k < s_nstates; k++)
		if ((st = tSetInput(s_exec, k + 1, &s_state[k].in)) != T_SUCCESS)
			return ERROR(20, st);
	if ((st = tForward(s_exec)) != T_SUCCESS)
		return ERROR(21, st);
	for (int k = 0; k < s_nstates; k++) {
		if ((st = tGetOutput(s_exec, s_state[k].output, &out)) != T_SUCCESS)
			return ERROR(22, st);
		state_update(&s_state[k], (const int8_t *)(uintptr_t)out.dptr_);
	}
	if ((st = tGetOutput(s_exec, s_result, &out)) != T_SUCCESS)
		return ERROR(23, st);
	for (int b = 0; b < AA_NS_BANDS; b++)
		gains[b] = s_sigmoid[((const int8_t *)(uintptr_t)out.dptr_)[b] + 128];
	return 0;
}
