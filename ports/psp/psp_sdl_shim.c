/**
 *    Name:        psp_sdl_shim.c
 *    Description: Native PSPSDK (pspgu, pspdisplay, pspaudio, pspctrl, psprtc) implementation
 *                 of the SDL2 interface used by ports/sdl2/main.c, settings.c, and actions.c.
 */
#include "SDL.h"

#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspaudio.h>
#include <pspctrl.h>
#include <psprtc.h>
#include <stdarg.h>

#define PSP_SCREEN_W 480
#define PSP_SCREEN_H 272
#define PSP_BUF_W    512

static unsigned int __attribute__((aligned(16))) gu_list[16384];
static volatile bool quit_requested = false;
static bool controller_added_sent = false;
static bool gu_initialized = false;

struct SDL_Window
{
	int w, h;
};

struct SDL_Renderer
{
	int w, h;
};

struct SDL_Texture
{
	int w, h;
	const void *pixels;
	int pitch_pixels;
	SDL_ScaleMode scale_mode;
};

struct SDL_GameController
{
	int index;
	uint32_t buttons_mask;
	Sint16 lx, ly;
};

static struct SDL_Window main_window = { PSP_SCREEN_W, PSP_SCREEN_H };
static struct SDL_Renderer main_renderer = { PSP_SCREEN_W, PSP_SCREEN_H };
static struct SDL_Texture main_texture;
static struct SDL_GameController main_pad = { 0, 0, 0, 0 };
static Uint8 dummy_keys[SDL_NUM_SCANCODES];

/* ---- Exit Callback Thread ---- */

static int exit_callback(int arg1, int arg2, void *common)
{
	(void)arg1;
	(void)arg2;
	(void)common;
	quit_requested = true;
	return 0;
}

static int callback_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
	sceKernelRegisterExitCallback(cbid);
	sceKernelSleepThreadCB();
	return 0;
}

/* ---- String Helpers ---- */

size_t SDL_strlcpy(char *dst, const char *src, size_t maxlen)
{
	size_t srclen = strlen(src);
	if (maxlen > 0)
	{
		size_t copy = srclen >= maxlen ? maxlen - 1 : srclen;
		memcpy(dst, src, copy);
		dst[copy] = '\0';
	}
	return srclen;
}

size_t SDL_strlcat(char *dst, const char *src, size_t maxlen)
{
	size_t dstlen = strlen(dst);
	size_t srclen = strlen(src);
	if (dstlen < maxlen)
		SDL_strlcpy(dst + dstlen, src, maxlen - dstlen);
	return dstlen + srclen;
}

/* ---- Core & Video (GU) ---- */

typedef struct
{
	uint16_t u, v;
	int16_t x, y, z;
} gu_vertex_t;

int SDL_Init(Uint32 flags)
{
	(void)flags;
	int thid = sceKernelCreateThread("s32_cb_thread", callback_thread, 0x11, 0xFA0, PSP_THREAD_ATTR_USER, 0);
	if (thid >= 0)
		sceKernelStartThread(thid, 0, 0);

	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

	sceGuInit();
	sceGuStart(GU_DIRECT, gu_list);
	sceGuDrawBuffer(GU_PSM_5650, (void *)0, PSP_BUF_W);
	sceGuDispBuffer(PSP_SCREEN_W, PSP_SCREEN_H, (void *)(PSP_BUF_W * PSP_SCREEN_H * 2), PSP_BUF_W);
	sceGuDepthBuffer((void *)(PSP_BUF_W * PSP_SCREEN_H * 4), PSP_BUF_W);
	sceGuOffset(2048 - (PSP_SCREEN_W / 2), 2048 - (PSP_SCREEN_H / 2));
	sceGuViewport(2048, 2048, PSP_SCREEN_W, PSP_SCREEN_H);
	sceGuScissor(0, 0, PSP_SCREEN_W, PSP_SCREEN_H);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuDisable(GU_DEPTH_TEST);
	sceGuDisable(GU_BLEND);
	sceGuEnable(GU_TEXTURE_2D);
	sceGuTexMode(GU_PSM_5650, 0, 0, 0);
	sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
	sceGuTexScale(1.0f, 1.0f);
	sceGuTexOffset(0.0f, 0.0f);
	sceGuClearColor(0);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuDisplay(GU_TRUE);
	gu_initialized = true;
	return 0;
}

void SDL_Quit(void)
{
	extern void psp_fm_me_shutdown(void);

	psp_fm_me_shutdown();    /* (the ME parked before the firmware takes the PSP back) */
	if (gu_initialized)
	{
		sceGuTerm();
		gu_initialized = false;
	}
	sceKernelExitGame();
}

const char *SDL_GetError(void) { return "none"; }

void SDL_Log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

void SDL_GetVersion(SDL_version *ver)
{
	if (ver) { ver->major = 2; ver->minor = 30; ver->patch = 0; }
}

static char psp_base_path[1024] = "ms0:/PSP/GAME/SegaSonic/";

void SDL_SetPSPBasePath(const char *path)
{
	if (path && *path)
		SDL_strlcpy(psp_base_path, path, sizeof(psp_base_path));
}

const char *SDL_GetCurrentVideoDriver(void) { return "pspgu-direct"; }
const char *SDL_GetCurrentAudioDriver(void) { return "pspaudio-direct"; }
int SDL_GetCPUCount(void) { return 1; }
char *SDL_GetBasePath(void) { return SDL_strdup(psp_base_path); }
char *SDL_GetPrefPath(const char *org, const char *app)
{
	(void)org;
	(void)app;
	return SDL_strdup(psp_base_path);
}

int SDL_ShowSimpleMessageBox(Uint32 flags, const char *title, const char *message, void *window)
{
	(void)flags;
	(void)title;
	(void)message;
	(void)window;
	return 0;
}

int SDL_SetHint(const char *name, const char *value)
{
	(void)name;
	(void)value;
	return SDL_TRUE;
}

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags)
{
	(void)title; (void)x; (void)y; (void)flags;
	main_window.w = w;
	main_window.h = h;
	return &main_window;
}

void SDL_SetWindowTitle(SDL_Window *window, const char *title) { (void)window; (void)title; }
Uint32 SDL_GetWindowFlags(SDL_Window *window) { (void)window; return SDL_WINDOW_FULLSCREEN_DESKTOP; }
int SDL_SetWindowFullscreen(SDL_Window *window, Uint32 flags) { (void)window; (void)flags; return 0; }
void SDL_SetWindowSize(SDL_Window *window, int w, int h) { (void)window; (void)w; (void)h; }
int SDL_GetWindowDisplayIndex(SDL_Window *window) { (void)window; return 0; }

int SDL_GetDisplayUsableBounds(int displayIndex, SDL_Rect *rect)
{
	(void)displayIndex;
	if (rect) { rect->x = 0; rect->y = 0; rect->w = PSP_SCREEN_W; rect->h = PSP_SCREEN_H; }
	return 0;
}

SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, int index, Uint32 flags)
{
	(void)window; (void)index; (void)flags;
	return &main_renderer;
}

int SDL_GetRendererInfo(SDL_Renderer *renderer, SDL_RendererInfo *info)
{
	(void)renderer;
	if (info) info->name = "pspgu";
	return 0;
}

int SDL_GetRendererOutputSize(SDL_Renderer *renderer, int *w, int *h)
{
	(void)renderer;
	if (w) *w = PSP_SCREEN_W;
	if (h) *h = PSP_SCREEN_H;
	return 0;
}

int SDL_RenderSetIntegerScale(SDL_Renderer *renderer, int enable) { (void)renderer; (void)enable; return 0; }
int SDL_SetRenderTarget(SDL_Renderer *renderer, SDL_Texture *texture) { (void)renderer; (void)texture; return 0; }

SDL_Texture *SDL_CreateTexture(SDL_Renderer *renderer, Uint32 format, int access, int w, int h)
{
	(void)renderer; (void)format; (void)access;
	main_texture.w = w;
	main_texture.h = h;
	main_texture.pixels = NULL;
	main_texture.pitch_pixels = w;
	main_texture.scale_mode = SDL_ScaleModeLinear;
	return &main_texture;
}

void SDL_DestroyTexture(SDL_Texture *texture) { (void)texture; }

int SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch)
{
	(void)rect;
	if (!texture || !pixels)
		return -1;
	sceKernelDcacheWritebackRange(pixels, (unsigned int)(pitch * texture->h));
	texture->pixels = pixels;
	texture->pitch_pixels = pitch / 2;
	return 0;
}

int SDL_LockTexture(SDL_Texture *texture, const SDL_Rect *rect, void **pixels, int *pitch)
{
	(void)texture; (void)rect; (void)pixels; (void)pitch;
	return -1;
}

void SDL_UnlockTexture(SDL_Texture *texture) { (void)texture; }
int SDL_SetTextureBlendMode(SDL_Texture *texture, SDL_BlendMode blendMode) { (void)texture; (void)blendMode; return 0; }

int SDL_SetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode scaleMode)
{
	if (texture)
		texture->scale_mode = scaleMode;
	return 0;
}

int SDL_RenderClear(SDL_Renderer *renderer)
{
	(void)renderer;
	sceGuStart(GU_DIRECT, gu_list);
	sceGuClearColor(0);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	return 0;
}

int SDL_RenderCopy(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *srcrect, const SDL_Rect *dstrect)
{
	(void)renderer;
	if (!texture || !texture->pixels)
		return 0;

	const int sx = srcrect ? srcrect->x : 0;
	const int sy = srcrect ? srcrect->y : 0;
	const int sw = srcrect ? srcrect->w : texture->w;
	const int sh = srcrect ? srcrect->h : texture->h;
	const int dx = dstrect ? dstrect->x : 0;
	const int dy = dstrect ? dstrect->y : 0;
	const int dw = dstrect ? dstrect->w : PSP_SCREEN_W;
	const int dh = dstrect ? dstrect->h : PSP_SCREEN_H;

	const int filter = (texture->scale_mode == SDL_ScaleModeLinear) ? GU_LINEAR : GU_NEAREST;
	sceGuTexMode(GU_PSM_5650, 0, 0, 0);
	sceGuTexFilter(filter, filter);
	sceGuTexImage(0, 512, 256, texture->pitch_pixels, texture->pixels);

	/* Render in 64-pixel wide strips for optimal PSP GE texture cache locality */
	for (int strip = 0; strip < sw; strip += 64)
	{
		const int chunk = (sw - strip > 64) ? 64 : (sw - strip);
		const int x0 = dx + (strip * dw) / sw;
		const int x1 = dx + ((strip + chunk) * dw) / sw;
		gu_vertex_t *v = (gu_vertex_t *)sceGuGetMemory(2 * sizeof(gu_vertex_t));

		v[0].u = (uint16_t)(sx + strip);
		v[0].v = (uint16_t)sy;
		v[0].x = (int16_t)x0;
		v[0].y = (int16_t)dy;
		v[0].z = 0;

		v[1].u = (uint16_t)(sx + strip + chunk);
		v[1].v = (uint16_t)(sy + sh);
		v[1].x = (int16_t)x1;
		v[1].y = (int16_t)(dy + dh);
		v[1].z = 0;

		sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
	}
	return 0;
}

void SDL_RenderPresent(SDL_Renderer *renderer)
{
	(void)renderer;
	sceKernelDcacheWritebackAll();
	sceGuFinish();
	sceGuSync(0, 0);
	sceGuSwapBuffers();
}

SDL_Surface *SDL_LoadBMP(const char *file) { (void)file; return NULL; }
SDL_Surface *SDL_ConvertSurfaceFormat(SDL_Surface *src, Uint32 pixel_format, Uint32 flags)
{
	(void)src; (void)pixel_format; (void)flags;
	return NULL;
}
void SDL_FreeSurface(SDL_Surface *surface) { (void)surface; }

/* ---- Input & Events ---- */

const Uint8 *SDL_GetKeyboardState(int *numkeys)
{
	if (numkeys) *numkeys = SDL_NUM_SCANCODES;
	return dummy_keys;
}

int SDL_GetModState(void) { return 0; }
SDL_Scancode SDL_GetScancodeFromName(const char *name) { (void)name; return SDL_SCANCODE_UNKNOWN; }
const char *SDL_GetScancodeName(SDL_Scancode scancode) { (void)scancode; return ""; }
Uint32 SDL_GetMouseState(int *x, int *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
int SDL_SetRelativeMouseMode(int enabled) { (void)enabled; return 0; }

static const char *const button_names[SDL_CONTROLLER_BUTTON_MAX] = {
	[SDL_CONTROLLER_BUTTON_A] = "a",
	[SDL_CONTROLLER_BUTTON_B] = "b",
	[SDL_CONTROLLER_BUTTON_X] = "x",
	[SDL_CONTROLLER_BUTTON_Y] = "y",
	[SDL_CONTROLLER_BUTTON_BACK] = "back",
	[SDL_CONTROLLER_BUTTON_GUIDE] = "guide",
	[SDL_CONTROLLER_BUTTON_START] = "start",
	[SDL_CONTROLLER_BUTTON_LEFTSTICK] = "leftstick",
	[SDL_CONTROLLER_BUTTON_RIGHTSTICK] = "rightstick",
	[SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = "leftshoulder",
	[SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = "rightshoulder",
	[SDL_CONTROLLER_BUTTON_DPAD_UP] = "dpup",
	[SDL_CONTROLLER_BUTTON_DPAD_DOWN] = "dpdown",
	[SDL_CONTROLLER_BUTTON_DPAD_LEFT] = "dpleft",
	[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = "dpright",
};

SDL_GameControllerButton SDL_GameControllerGetButtonFromString(const char *pchString)
{
	if (!pchString)
		return SDL_CONTROLLER_BUTTON_INVALID;
	for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; i++)
		if (button_names[i] && strcmp(button_names[i], pchString) == 0)
			return (SDL_GameControllerButton)i;
	return SDL_CONTROLLER_BUTTON_INVALID;
}

const char *SDL_GameControllerGetStringForButton(SDL_GameControllerButton button)
{
	if (button >= 0 && button < SDL_CONTROLLER_BUTTON_MAX && button_names[button])
		return button_names[button];
	return "";
}

int SDL_NumJoysticks(void) { return 1; }
const char *SDL_JoystickNameForIndex(int device_index) { (void)device_index; return "PSP Controller"; }
SDL_JoystickGUID SDL_JoystickGetDeviceGUID(int device_index)
{
	(void)device_index;
	SDL_JoystickGUID guid = { { 0 } };
	return guid;
}
void SDL_JoystickGetGUIDString(SDL_JoystickGUID guid, char *pszGUID, int cbGUID)
{
	(void)guid;
	SDL_strlcpy(pszGUID, "00000000000000000000000000000000", (size_t)cbGUID);
}
int SDL_IsGameController(int joystick_index) { return joystick_index == 0; }
SDL_GameController *SDL_GameControllerOpen(int joystick_index) { return joystick_index == 0 ? &main_pad : NULL; }
void SDL_GameControllerClose(SDL_GameController *gamecontroller) { (void)gamecontroller; }
SDL_GameController *SDL_GameControllerFromInstanceID(SDL_JoystickID joyid) { return joyid == 0 ? &main_pad : NULL; }
SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController *gamecontroller) { return (SDL_Joystick *)gamecontroller; }
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick *joystick) { (void)joystick; return 0; }

Uint8 SDL_GameControllerGetButton(SDL_GameController *gamecontroller, SDL_GameControllerButton button)
{
	if (!gamecontroller || button < 0 || button >= SDL_CONTROLLER_BUTTON_MAX)
		return 0;
	return (gamecontroller->buttons_mask >> button) & 1u;
}

Sint16 SDL_GameControllerGetAxis(SDL_GameController *gamecontroller, SDL_GameControllerAxis axis)
{
	if (!gamecontroller)
		return 0;
	if (axis == SDL_CONTROLLER_AXIS_LEFTX)
		return gamecontroller->lx;
	if (axis == SDL_CONTROLLER_AXIS_LEFTY)
		return gamecontroller->ly;
	return 0;
}

static uint32_t pending_buttons_down = 0;
static bool polled_this_batch = false;

static void poll_psp_pad(void)
{
	SceCtrlData pad;
	uint32_t mask = 0;

	sceCtrlPeekBufferPositive(&pad, 1);
	if (pad.Buttons & PSP_CTRL_CROSS)    mask |= 1u << SDL_CONTROLLER_BUTTON_A;
	if (pad.Buttons & PSP_CTRL_CIRCLE)   mask |= 1u << SDL_CONTROLLER_BUTTON_B;
	if (pad.Buttons & PSP_CTRL_SQUARE)   mask |= 1u << SDL_CONTROLLER_BUTTON_X;
	if (pad.Buttons & PSP_CTRL_TRIANGLE) mask |= 1u << SDL_CONTROLLER_BUTTON_Y;
	if (pad.Buttons & PSP_CTRL_SELECT)   mask |= 1u << SDL_CONTROLLER_BUTTON_BACK;
	if (pad.Buttons & PSP_CTRL_START)    mask |= 1u << SDL_CONTROLLER_BUTTON_START;
	if (pad.Buttons & PSP_CTRL_LTRIGGER) mask |= 1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
	if (pad.Buttons & PSP_CTRL_RTRIGGER) mask |= 1u << SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
	if (pad.Buttons & PSP_CTRL_UP)       mask |= 1u << SDL_CONTROLLER_BUTTON_DPAD_UP;
	if (pad.Buttons & PSP_CTRL_DOWN)     mask |= 1u << SDL_CONTROLLER_BUTTON_DPAD_DOWN;
	if (pad.Buttons & PSP_CTRL_LEFT)     mask |= 1u << SDL_CONTROLLER_BUTTON_DPAD_LEFT;
	if (pad.Buttons & PSP_CTRL_RIGHT)    mask |= 1u << SDL_CONTROLLER_BUTTON_DPAD_RIGHT;

	pending_buttons_down |= mask & ~main_pad.buttons_mask;
	main_pad.buttons_mask = mask;

	int lx = ((int)pad.Lx - 128) * 256;
	int ly = ((int)pad.Ly - 128) * 256;
	if (lx > -4096 && lx < 4096) lx = 0;
	if (ly > -4096 && ly < 4096) ly = 0;
	main_pad.lx = (Sint16)(lx < -32767 ? -32767 : (lx > 32767 ? 32767 : lx));
	main_pad.ly = (Sint16)(ly < -32767 ? -32767 : (ly > 32767 ? 32767 : ly));
}

int SDL_PollEvent(SDL_Event *event)
{
	if (!event)
		return 0;
	if (quit_requested)
	{
		event->type = SDL_QUIT;
		return 1;
	}
	if (!controller_added_sent)
	{
		controller_added_sent = true;
		event->type = SDL_CONTROLLERDEVICEADDED;
		event->cdevice.which = 0;
		return 1;
	}
	if (!polled_this_batch)
	{
		poll_psp_pad();
		polled_this_batch = true;
	}
	if (pending_buttons_down != 0)
	{
		for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++)
			if (pending_buttons_down & (1u << b))
			{
				pending_buttons_down &= ~(1u << b);
				event->type = SDL_CONTROLLERBUTTONDOWN;
				event->cbutton.which = 0;
				event->cbutton.button = (Uint8)b;
				return 1;
			}
	}
	polled_this_batch = false;
	return 0;
}

/* ---- Native PSP Hardware Audio Ringbuffer & Thread ---- */

#define AUDIO_SAMPLES_BLOCK 1024
#define AUDIO_RING_SAMPLES  16384    /* power of two stereo sample pairs */
#define AUDIO_RING_MASK     (AUDIO_RING_SAMPLES - 1)

static int16_t audio_ring[AUDIO_RING_SAMPLES * 2] __attribute__((aligned(64)));
static volatile uint32_t audio_read_pos = 0;
static volatile uint32_t audio_write_pos = 0;
static volatile bool audio_paused = true;
static volatile bool audio_running = false;
static int hw_audio_ch = -1;
static SceUID audio_thid = -1;

static int audio_thread_func(SceSize args, void *argp)
{
	static int16_t out_buf[2][AUDIO_SAMPLES_BLOCK * 2] __attribute__((aligned(64)));
	int buf_idx = 0;
	(void)args;
	(void)argp;

	while (audio_running)
	{
		int16_t *dst = out_buf[buf_idx];
		buf_idx ^= 1;

		uint32_t r = audio_read_pos;
		uint32_t w = audio_write_pos;
		uint32_t avail = w - r;

		if (audio_paused || avail < AUDIO_SAMPLES_BLOCK)
		{
			memset(dst, 0, sizeof(out_buf[0]));
			if (!audio_paused && avail > 0)
			{
				for (uint32_t i = 0; i < avail; i++)
				{
					const uint32_t idx = (r + i) & AUDIO_RING_MASK;
					dst[i * 2]     = audio_ring[idx * 2];
					dst[i * 2 + 1] = audio_ring[idx * 2 + 1];
				}
				audio_read_pos = r + avail;
			}
		}
		else
		{
			for (uint32_t i = 0; i < AUDIO_SAMPLES_BLOCK; i++)
			{
				const uint32_t idx = (r + i) & AUDIO_RING_MASK;
				dst[i * 2]     = audio_ring[idx * 2];
				dst[i * 2 + 1] = audio_ring[idx * 2 + 1];
			}
			audio_read_pos = r + AUDIO_SAMPLES_BLOCK;
		}
		sceAudioOutputPannedBlocking(hw_audio_ch, PSP_AUDIO_VOLUME_MAX, PSP_AUDIO_VOLUME_MAX, dst);
	}
	sceKernelExitDeleteThread(0);
	return 0;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(const char *device, int iscapture, const SDL_AudioSpec *desired,
	SDL_AudioSpec *obtained, int allowed_changes)
{
	(void)device; (void)iscapture; (void)desired; (void)obtained; (void)allowed_changes;
	hw_audio_ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, AUDIO_SAMPLES_BLOCK, PSP_AUDIO_FORMAT_STEREO);
	if (hw_audio_ch < 0)
		return 0;
	audio_read_pos = audio_write_pos = 0;
	audio_paused = true;
	audio_running = true;
	audio_thid = sceKernelCreateThread("s32_audio", audio_thread_func, 0x12, 0x4000, PSP_THREAD_ATTR_USER, NULL);
	if (audio_thid >= 0)
		sceKernelStartThread(audio_thid, 0, NULL);
	return 1;
}

void SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on)
{
	(void)dev;
	audio_paused = (pause_on != 0);
}

int SDL_QueueAudio(SDL_AudioDeviceID dev, const void *data, Uint32 len)
{
	(void)dev;
	const int16_t *src = (const int16_t *)data;
	const uint32_t pairs = len / (2 * sizeof(int16_t));
	uint32_t w = audio_write_pos;
	uint32_t r = audio_read_pos;
	uint32_t free_space = AUDIO_RING_SAMPLES - (w - r);
	uint32_t to_write = pairs < free_space ? pairs : free_space;

	for (uint32_t i = 0; i < to_write; i++)
	{
		const uint32_t idx = (w + i) & AUDIO_RING_MASK;
		audio_ring[idx * 2]     = src[i * 2];
		audio_ring[idx * 2 + 1] = src[i * 2 + 1];
	}
	audio_write_pos = w + to_write;
	return 0;
}

Uint32 SDL_GetQueuedAudioSize(SDL_AudioDeviceID dev)
{
	(void)dev;
	const uint32_t avail = audio_write_pos - audio_read_pos;
	return avail * 4u;
}

void SDL_ClearQueuedAudio(SDL_AudioDeviceID dev)
{
	(void)dev;
	audio_read_pos = audio_write_pos;
}

void SDL_CloseAudioDevice(SDL_AudioDeviceID dev)
{
	(void)dev;
	audio_running = false;
	if (audio_thid >= 0)
	{
		sceKernelWaitThreadEnd(audio_thid, NULL);
		audio_thid = -1;
	}
	if (hw_audio_ch >= 0)
	{
		sceAudioChRelease(hw_audio_ch);
		hw_audio_ch = -1;
	}
}

/* ---- High-Resolution Timers ---- */

uint64_t SDL_GetPerformanceCounter(void)
{
	uint64_t tick = 0;
	sceRtcGetCurrentTick(&tick);
	return tick;
}

uint64_t SDL_GetPerformanceFrequency(void)
{
	return (uint64_t)sceRtcGetTickResolution();
}

void SDL_Delay(Uint32 ms)
{
	sceKernelDelayThread(ms * 1000u);
}
