/**
 *    Name:        psp_fm_me.c
 *    Description: the two YM3438s' samples made on the PSP's Media Engine
 *
 *    The FM chips' samples are most of the sound's work, and pure computation: the Z80's program decides
 *    what to write and when, and the samples follow from the writes alone. So the main CPU keeps running
 *    the Z80 and keeps a copy of each chip for what the Z80 reads back (status, timers, IRQ), and the writes
 *    of a frame, each with the sample it falls on, go to the ME as a list. The ME makes the frame's samples
 *    while the main CPU goes on with the next frame (and its picture); they are heard one frame later, the
 *    RF5C68's held back as much (runtime/src/sound_chips.c).
 *
 *    The ME runs the same code (runtime/src/ym3438.c) on chips of its own, at half rate (a pair of samples
 *    at once, s32_fm_generate_pair), whatever the settings say for the main CPU.
 *
 *    Where there is no ME to use (PPSSPP, kcall.prx missing, a firmware that refuses it) nothing changes:
 *    the chips run on the main CPU as before. The ME's start and stop (me.c, me_handler.S, kcall.c) are
 *    the ones of the Animal Crossing port (from GhuArch).
 *
 *    Caches: the control block is only touched through uncached addresses; the main CPU writes a job's list
 *    back from its cache before handing it over and drops its copy of the samples before reading them; the
 *    ME empties its whole cache around each job.
 */
#include "me/me.h"

#include "s32/ym3438.h"

#include <pspkernel.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FM_EVENTS_MAX     4096
#define FM_SAMPLES_MAX    2048      /* a frame is about 932 */
#define JOB_TIMEOUT_US    200000
#define PARK_TIMEOUT_US   200000

enum { EVENT_WRITE, EVENT_TIMER };

typedef struct fm_event
{
	uint32_t sample;        /* the chip's sample it happens before */
	uint8_t chip;
	uint8_t type;
	uint8_t offset;         /* the port written, or the timer */
	uint8_t data;
} fm_event;

typedef struct fm_job
{
	uint32_t count;
	uint32_t due;                                   /* both chips' samples made by the end of the frame */
	uint32_t made[2];
	fm_event events[FM_EVENTS_MAX];
	int32_t out[2][FM_SAMPLES_MAX * 2] __attribute__((aligned(64)));
} __attribute__((aligned(64))) fm_job;

typedef struct me_shared
{
	volatile uint32_t request, done;    /* the main CPU counts jobs up, the ME echoes the last it did */
	volatile uint32_t job;              /* which of the two */
	volatile uint32_t park, parked;
	volatile uint32_t busy_loops;       /* the ME's idle loops while a job was due: 0 means it never waited */
} __attribute__((aligned(64))) me_shared;

static me_shared shared_raw;
#define SHARED ((me_shared *)ME_UNCACHED(&shared_raw))

static fm_job jobs[2];
static s32_fm me_chips[2] __attribute__((aligned(64)));
static uint32_t me_samples[2] __attribute__((aligned(64)));

static bool on;
static int filling;             /* the job the main CPU writes this frame's events into */
static uint32_t submitted;      /* the request of the job the ME has, 0: none yet */
static uint32_t wait_us_total, jobs_total;

/* ---- on the ME ---- */

static void me_generate(int chip, uint32_t due, fm_job *job, bool end)
{
	s32_fm *const fm = &me_chips[chip];
	int32_t *const out = job->out[chip];
	uint32_t made = job->made[chip];
	int32_t avail = (int32_t)(due - me_samples[chip]);

	if (avail <= 0)
		return;
	if (!end)
		avail &= ~1;
	while (avail >= 2)
	{
		int32_t pair[4];

		s32_fm_generate_pair(fm, pair);
		if (made + 2 <= FM_SAMPLES_MAX)
		{
			out[made * 2] = pair[0];
			out[made * 2 + 1] = pair[1];
			out[made * 2 + 2] = pair[2];
			out[made * 2 + 3] = pair[3];
			made += 2;
		}
		me_samples[chip] += 2;
		avail -= 2;
	}
	if (avail == 1)
	{
		int32_t one[2];

		s32_fm_generate(fm, one);
		if (made + 1 <= FM_SAMPLES_MAX)
		{
			out[made * 2] = one[0];
			out[made * 2 + 1] = one[1];
			made++;
		}
		me_samples[chip]++;
	}
	job->made[chip] = made;
}

static void me_run_job(fm_job *job)
{
	job->made[0] = job->made[1] = 0;
	for (uint32_t index = 0; index < job->count && index < FM_EVENTS_MAX; index++)
	{
		const fm_event *const event = &job->events[index];
		const int chip = event->chip & 1;

		me_generate(chip, event->sample, job, false);
		if (event->type == EVENT_WRITE)
			s32_fm_write(&me_chips[chip], event->offset, event->data);
		else
			s32_fm_timer_expired(&me_chips[chip], event->offset);
	}
	me_generate(0, job->due, job, true);
	me_generate(1, job->due, job, true);
}

static void me_main(void)
{
	me_shared *const shared = SHARED;
	uint32_t last = shared->done;

	__asm__ volatile("ctc1 $0, $31");    /* no FPU exceptions: nothing here would handle them */
	for (;;)
	{
		uint32_t request;

		if (shared->park)
		{
			me_dcache_writeback_invalidate_all();
			shared->parked = 1;
			for (;;)
				__asm__ volatile("nop; nop; nop; nop; nop; nop; nop; nop");
		}
		request = shared->request;
		if (request == last)
		{
			for (volatile int spin = 0; spin < 64; spin++)
			{
			}
			continue;
		}
		me_dcache_writeback_invalidate_all();    /* the job as the main CPU left it */
		if (shared->job < 2)
			me_run_job(&jobs[shared->job]);
		me_dcache_writeback_invalidate_all();    /* the samples, and the chips, to memory */
		shared->done = last = request;
	}
}

/* ---- on the main CPU ---- */

static void me_park(void)
{
	me_shared *const shared = SHARED;
	const uint32_t start = sceKernelGetSystemTimeLow();

	shared->park = 1;
	while (!shared->parked && sceKernelGetSystemTimeLow() - start < PARK_TIMEOUT_US)
	{
	}
}

static bool me_wait(uint32_t request)
{
	me_shared *const shared = SHARED;
	const uint32_t start = sceKernelGetSystemTimeLow();

	while (shared->done != request)
	{
		if (sceKernelGetSystemTimeLow() - start > JOB_TIMEOUT_US)
			return false;
		sceKernelDelayThread(100);
	}
	wait_us_total += sceKernelGetSystemTimeLow() - start;
	return true;
}

static void me_submit(int job)
{
	me_shared *const shared = SHARED;
	const fm_job *const filled = &jobs[job];
	const uint32_t size = (uint32_t)((const uint8_t *)&filled->events[filled->count < FM_EVENTS_MAX ? filled->count : FM_EVENTS_MAX]
		- (const uint8_t *)filled);

	sceKernelDcacheWritebackRange(filled, (size + 63u) & ~63u);
	shared->job = (uint32_t)job;
	submitted = shared->request + 1;
	shared->request = submitted;
}

static void turn_off(const char *why)
{
	on = false;
	fprintf(stderr, "ME: %s, the FM chips run on the main CPU\n", why);
	me_park();
	me_shutdown();
}

bool psp_fm_me_start(const char *modules_dir, const s32_fm *chip0, const s32_fm *chip1, uint32_t samples)
{
	me_shared *const shared = SHARED;

	if (!me_init(modules_dir))
	{
		fprintf(stderr, "ME: not available (kcall.prx missing, or PPSSPP), the FM chips run on the main CPU\n");
		return false;
	}
	memcpy(&me_chips[0], chip0, sizeof(me_chips[0]));
	memcpy(&me_chips[1], chip1, sizeof(me_chips[1]));
	for (int chip = 0; chip < 2; chip++)
	{
		me_chips[chip].host = NULL;
		me_chips[chip].set_timer = NULL;
		me_chips[chip].update_irq = NULL;
		me_chips[chip].set_busy_end = NULL;
		me_chips[chip].is_busy = NULL;
		me_samples[chip] = samples;
	}
	memset(jobs, 0, sizeof(jobs));
	shared->request = shared->done = 0;
	shared->job = 2;    /* (an empty job) */
	shared->park = shared->parked = 0;
	sceKernelDcacheWritebackInvalidateAll();
	if (!me_start(me_main))
	{
		fprintf(stderr, "ME: failed to start, the FM chips run on the main CPU\n");
		me_shutdown();
		return false;
	}
	/* an empty job: it answers before any sound depends on it */
	submitted = shared->request + 1;
	shared->request = submitted;
	if (!me_wait(submitted))
	{
		turn_off("did not answer");
		return false;
	}
	submitted = 0;
	filling = 0;
	jobs[0].count = 0;
	on = true;
	fprintf(stderr, "ME: running, the FM chips are on the Media Engine\n");
	return true;
}

bool psp_fm_me_active(void)
{
	return on;
}

void psp_fm_me_event(int chip, int type, int offset, uint8_t data, uint32_t sample)
{
	fm_job *const job = &jobs[filling];

	if (job->count >= FM_EVENTS_MAX)
		return;    /* (never seen: a frame has a few hundred) */
	job->events[job->count].sample = sample;
	job->events[job->count].chip = (uint8_t)chip;
	job->events[job->count].type = (uint8_t)type;
	job->events[job->count].offset = (uint8_t)offset;
	job->events[job->count].data = data;
	job->count++;
}

void psp_fm_me_write(int chip, int offset, uint8_t data, uint32_t sample)
{
	psp_fm_me_event(chip, EVENT_WRITE, offset, data, sample);
}

void psp_fm_me_timer(int chip, int timer, uint32_t sample)
{
	psp_fm_me_event(chip, EVENT_TIMER, timer, 0, sample);
}

/* The end of a frame: the last frame's samples (the ME made them while this frame ran), then this frame's
   writes to the ME. False if the ME stopped answering: then nothing is given, and the chips go back to the
   main CPU for good. */
bool psp_fm_me_end_frame(uint32_t due, const int32_t **samples0, size_t *count0, const int32_t **samples1,
	size_t *count1)
{
	*samples0 = *samples1 = NULL;
	*count0 = *count1 = 0;
	if (!on)
		return false;
	if (submitted)
	{
		const fm_job *done_job = &jobs[filling ^ 1];

		if (!me_wait(submitted))
		{
			turn_off("stopped answering");
			return false;
		}
		jobs_total++;
		sceKernelDcacheInvalidateRange((void *)done_job->out, sizeof(done_job->out));
		/* (made[] shares the job's first cache line with what the main CPU wrote: read it uncached) */
		*count0 = ((volatile const fm_job *)ME_UNCACHED(done_job))->made[0];
		*count1 = ((volatile const fm_job *)ME_UNCACHED(done_job))->made[1];
		*samples0 = done_job->out[0];
		*samples1 = done_job->out[1];
	}
	jobs[filling].due = due;
	me_submit(filling);
	filling ^= 1;
	jobs[filling].count = 0;
	return true;
}

/* For the log: the average wait at the end of a frame for the ME, in microseconds, since the last call */
uint32_t psp_fm_me_take_wait_us(void)
{
	const uint32_t average = jobs_total ? wait_us_total / jobs_total : 0;

	wait_us_total = 0;
	jobs_total = 0;
	return average;
}

void psp_fm_me_shutdown(void)
{
	if (!on)
		return;
	on = false;
	me_park();
	me_shutdown();
}
