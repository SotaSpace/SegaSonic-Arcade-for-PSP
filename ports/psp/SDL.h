/**
 *    Name:        SDL.h (PSP Native GU/Audio/Ctrl Shim)
 *    Description: Direct PSPSDK (pspgu, pspdisplay, pspaudio, pspctrl, psprtc) backend
 *                 for SegaSonic PSP, eliminating SDL2/OpenGL overhead on Allegrex.
 */
#ifndef PSP_SDL_SHIM_H
#define PSP_SDL_SHIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef int16_t Sint16;
typedef int32_t Sint32;
typedef int64_t Sint64;
typedef int32_t SDL_Keycode;
typedef int32_t SDL_JoystickID;
typedef uint32_t SDL_AudioDeviceID;
typedef uint16_t SDL_AudioFormat;

#define SDL_FALSE 0
#define SDL_TRUE  1

#define SDL_arraysize(array) (sizeof(array) / sizeof((array)[0]))
#define SDL_min(x, y) (((x) < (y)) ? (x) : (y))
#define SDL_max(x, y) (((x) > (y)) ? (x) : (y))
#define SDL_zero(x) memset(&(x), 0, sizeof(x))
#define SDL_malloc malloc
#define SDL_free free
#define SDL_strdup strdup
#define SDL_strcasecmp strcasecmp

size_t SDL_strlcpy(char *dst, const char *src, size_t maxlen);
size_t SDL_strlcat(char *dst, const char *src, size_t maxlen);

#define SDL_INIT_VIDEO          0x00000020u
#define SDL_INIT_AUDIO          0x00000010u
#define SDL_INIT_GAMECONTROLLER 0x00002000u

int SDL_Init(Uint32 flags);
void SDL_SetPSPBasePath(const char *path);
void SDL_Quit(void);
const char *SDL_GetError(void);
void SDL_Log(const char *fmt, ...);

typedef struct SDL_version
{
	Uint8 major;
	Uint8 minor;
	Uint8 patch;
} SDL_version;

void SDL_GetVersion(SDL_version *ver);
const char *SDL_GetCurrentVideoDriver(void);
const char *SDL_GetCurrentAudioDriver(void);
int SDL_GetCPUCount(void);
char *SDL_GetBasePath(void);
char *SDL_GetPrefPath(const char *org, const char *app);

#define SDL_MESSAGEBOX_ERROR 0x00000010u
int SDL_ShowSimpleMessageBox(Uint32 flags, const char *title, const char *message, void *window);

#define SDL_HINT_RENDER_SCALE_QUALITY "SDL_RENDER_SCALE_QUALITY"
#define SDL_HINT_GAMECONTROLLERCONFIG "SDL_GAMECONTROLLERCONFIG"
#define SDL_HINT_RENDER_DRIVER        "SDL_RENDER_DRIVER"
int SDL_SetHint(const char *name, const char *value);

typedef struct SDL_Rect
{
	int x, y;
	int w, h;
} SDL_Rect;

typedef struct SDL_Window SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture SDL_Texture;

typedef struct SDL_Surface
{
	int w, h;
	int pitch;
	void *pixels;
} SDL_Surface;

typedef struct SDL_RendererInfo
{
	const char *name;
} SDL_RendererInfo;

#define SDL_WINDOWPOS_CENTERED       0
#define SDL_WINDOW_RESIZABLE         0x00000020u
#define SDL_WINDOW_FULLSCREEN_DESKTOP 0x00001001u

#define SDL_RENDERER_SOFTWARE        0x00000001u
#define SDL_RENDERER_ACCELERATED     0x00000002u
#define SDL_RENDERER_PRESENTVSYNC    0x00000004u

#define SDL_PIXELFORMAT_ARGB8888     1
#define SDL_PIXELFORMAT_BGR565       2

#define SDL_TEXTUREACCESS_STATIC     0
#define SDL_TEXTUREACCESS_STREAMING  1
#define SDL_TEXTUREACCESS_TARGET     2

typedef enum
{
	SDL_ScaleModeNearest,
	SDL_ScaleModeLinear
} SDL_ScaleMode;

typedef enum
{
	SDL_BLENDMODE_NONE = 0,
	SDL_BLENDMODE_BLEND = 1,
	SDL_BLENDMODE_ADD = 2,
	SDL_BLENDMODE_MOD = 4
} SDL_BlendMode;

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags);
void SDL_SetWindowTitle(SDL_Window *window, const char *title);
Uint32 SDL_GetWindowFlags(SDL_Window *window);
int SDL_SetWindowFullscreen(SDL_Window *window, Uint32 flags);
void SDL_SetWindowSize(SDL_Window *window, int w, int h);
int SDL_GetWindowDisplayIndex(SDL_Window *window);
int SDL_GetDisplayUsableBounds(int displayIndex, SDL_Rect *rect);

SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, int index, Uint32 flags);
int SDL_GetRendererInfo(SDL_Renderer *renderer, SDL_RendererInfo *info);
int SDL_GetRendererOutputSize(SDL_Renderer *renderer, int *w, int *h);
int SDL_RenderSetIntegerScale(SDL_Renderer *renderer, int enable);
int SDL_SetRenderTarget(SDL_Renderer *renderer, SDL_Texture *texture);
int SDL_RenderClear(SDL_Renderer *renderer);
int SDL_RenderCopy(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *srcrect, const SDL_Rect *dstrect);
void SDL_RenderPresent(SDL_Renderer *renderer);

SDL_Texture *SDL_CreateTexture(SDL_Renderer *renderer, Uint32 format, int access, int w, int h);
void SDL_DestroyTexture(SDL_Texture *texture);
int SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch);
int SDL_LockTexture(SDL_Texture *texture, const SDL_Rect *rect, void **pixels, int *pitch);
void SDL_UnlockTexture(SDL_Texture *texture);
int SDL_SetTextureBlendMode(SDL_Texture *texture, SDL_BlendMode blendMode);
int SDL_SetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode scaleMode);

SDL_Surface *SDL_LoadBMP(const char *file);
SDL_Surface *SDL_ConvertSurfaceFormat(SDL_Surface *src, Uint32 pixel_format, Uint32 flags);
void SDL_FreeSurface(SDL_Surface *surface);

/* ---- Scancodes, Keycodes & Controllers ---- */

typedef enum
{
	SDL_SCANCODE_UNKNOWN = 0,
	SDL_SCANCODE_A = 4,
	SDL_SCANCODE_B = 5,
	SDL_SCANCODE_C = 6,
	SDL_SCANCODE_D = 7,
	SDL_SCANCODE_E = 8,
	SDL_SCANCODE_F = 9,
	SDL_SCANCODE_G = 10,
	SDL_SCANCODE_H = 11,
	SDL_SCANCODE_I = 12,
	SDL_SCANCODE_J = 13,
	SDL_SCANCODE_K = 14,
	SDL_SCANCODE_L = 15,
	SDL_SCANCODE_M = 16,
	SDL_SCANCODE_N = 17,
	SDL_SCANCODE_O = 18,
	SDL_SCANCODE_P = 19,
	SDL_SCANCODE_Q = 20,
	SDL_SCANCODE_R = 21,
	SDL_SCANCODE_S = 22,
	SDL_SCANCODE_T = 23,
	SDL_SCANCODE_U = 24,
	SDL_SCANCODE_V = 25,
	SDL_SCANCODE_W = 26,
	SDL_SCANCODE_X = 27,
	SDL_SCANCODE_Y = 28,
	SDL_SCANCODE_Z = 29,
	SDL_SCANCODE_1 = 30,
	SDL_SCANCODE_2 = 31,
	SDL_SCANCODE_3 = 32,
	SDL_SCANCODE_4 = 33,
	SDL_SCANCODE_5 = 34,
	SDL_SCANCODE_6 = 35,
	SDL_SCANCODE_7 = 36,
	SDL_SCANCODE_8 = 37,
	SDL_SCANCODE_9 = 38,
	SDL_SCANCODE_0 = 39,
	SDL_SCANCODE_RETURN = 40,
	SDL_SCANCODE_ESCAPE = 41,
	SDL_SCANCODE_BACKSPACE = 42,
	SDL_SCANCODE_TAB = 43,
	SDL_SCANCODE_SPACE = 44,
	SDL_SCANCODE_MINUS = 45,
	SDL_SCANCODE_EQUALS = 46,
	SDL_SCANCODE_LEFTBRACKET = 47,
	SDL_SCANCODE_RIGHTBRACKET = 48,
	SDL_SCANCODE_BACKSLASH = 49,
	SDL_SCANCODE_SEMICOLON = 51,
	SDL_SCANCODE_APOSTROPHE = 52,
	SDL_SCANCODE_COMMA = 54,
	SDL_SCANCODE_PERIOD = 55,
	SDL_SCANCODE_SLASH = 56,
	SDL_SCANCODE_CAPSLOCK = 57,
	SDL_SCANCODE_F1 = 58,
	SDL_SCANCODE_F2 = 59,
	SDL_SCANCODE_F3 = 60,
	SDL_SCANCODE_F4 = 61,
	SDL_SCANCODE_F5 = 62,
	SDL_SCANCODE_F6 = 63,
	SDL_SCANCODE_F7 = 64,
	SDL_SCANCODE_F8 = 65,
	SDL_SCANCODE_F9 = 66,
	SDL_SCANCODE_F10 = 67,
	SDL_SCANCODE_F11 = 68,
	SDL_SCANCODE_F12 = 69,
	SDL_SCANCODE_PAUSE = 72,
	SDL_SCANCODE_INSERT = 73,
	SDL_SCANCODE_HOME = 74,
	SDL_SCANCODE_PAGEUP = 75,
	SDL_SCANCODE_DELETE = 76,
	SDL_SCANCODE_END = 77,
	SDL_SCANCODE_PAGEDOWN = 78,
	SDL_SCANCODE_RIGHT = 79,
	SDL_SCANCODE_LEFT = 80,
	SDL_SCANCODE_DOWN = 81,
	SDL_SCANCODE_UP = 82,
	SDL_SCANCODE_KP_ENTER = 88,
	SDL_SCANCODE_KP_1 = 89,
	SDL_SCANCODE_KP_2 = 90,
	SDL_SCANCODE_KP_3 = 91,
	SDL_SCANCODE_KP_4 = 92,
	SDL_SCANCODE_KP_5 = 93,
	SDL_SCANCODE_KP_6 = 94,
	SDL_SCANCODE_KP_7 = 95,
	SDL_SCANCODE_KP_8 = 96,
	SDL_SCANCODE_KP_9 = 97,
	SDL_SCANCODE_KP_0 = 98,
	SDL_SCANCODE_KP_PERIOD = 99,
	SDL_SCANCODE_LCTRL = 224,
	SDL_SCANCODE_LSHIFT = 225,
	SDL_SCANCODE_LALT = 226,
	SDL_SCANCODE_RCTRL = 228,
	SDL_SCANCODE_RSHIFT = 229,
	SDL_SCANCODE_RALT = 230,
	SDL_NUM_SCANCODES = 256
} SDL_Scancode;

enum
{
	SDLK_ESCAPE = 27,
	SDLK_RETURN = '\r',
	SDLK_F3 = 1073741884,
	SDLK_F4 = 1073741885,
	SDLK_F5 = 1073741886,
	SDLK_F6 = 1073741887,
	SDLK_F7 = 1073741888,
	SDLK_F8 = 1073741889,
	SDLK_F11 = 1073741892
};

#define KMOD_ALT 0x0300

const Uint8 *SDL_GetKeyboardState(int *numkeys);
int SDL_GetModState(void);
SDL_Scancode SDL_GetScancodeFromName(const char *name);
const char *SDL_GetScancodeName(SDL_Scancode scancode);

#define SDL_BUTTON_LMASK 0x01u
#define SDL_BUTTON_RMASK 0x04u
Uint32 SDL_GetMouseState(int *x, int *y);
int SDL_SetRelativeMouseMode(int enabled);

typedef enum
{
	SDL_CONTROLLER_BUTTON_INVALID = -1,
	SDL_CONTROLLER_BUTTON_A = 0,
	SDL_CONTROLLER_BUTTON_B = 1,
	SDL_CONTROLLER_BUTTON_X = 2,
	SDL_CONTROLLER_BUTTON_Y = 3,
	SDL_CONTROLLER_BUTTON_BACK = 4,
	SDL_CONTROLLER_BUTTON_GUIDE = 5,
	SDL_CONTROLLER_BUTTON_START = 6,
	SDL_CONTROLLER_BUTTON_LEFTSTICK = 7,
	SDL_CONTROLLER_BUTTON_RIGHTSTICK = 8,
	SDL_CONTROLLER_BUTTON_LEFTSHOULDER = 9,
	SDL_CONTROLLER_BUTTON_RIGHTSHOULDER = 10,
	SDL_CONTROLLER_BUTTON_DPAD_UP = 11,
	SDL_CONTROLLER_BUTTON_DPAD_DOWN = 12,
	SDL_CONTROLLER_BUTTON_DPAD_LEFT = 13,
	SDL_CONTROLLER_BUTTON_DPAD_RIGHT = 14,
	SDL_CONTROLLER_BUTTON_MAX = 15
} SDL_GameControllerButton;

typedef enum
{
	SDL_CONTROLLER_AXIS_INVALID = -1,
	SDL_CONTROLLER_AXIS_LEFTX = 0,
	SDL_CONTROLLER_AXIS_LEFTY = 1,
	SDL_CONTROLLER_AXIS_RIGHTX = 2,
	SDL_CONTROLLER_AXIS_RIGHTY = 3,
	SDL_CONTROLLER_AXIS_TRIGGERLEFT = 4,
	SDL_CONTROLLER_AXIS_TRIGGERRIGHT = 5,
	SDL_CONTROLLER_AXIS_MAX = 6
} SDL_GameControllerAxis;

typedef struct SDL_GameController SDL_GameController;
typedef struct SDL_Joystick SDL_Joystick;
typedef struct { Uint8 data[16]; } SDL_JoystickGUID;

int SDL_NumJoysticks(void);
const char *SDL_JoystickNameForIndex(int device_index);
SDL_JoystickGUID SDL_JoystickGetDeviceGUID(int device_index);
void SDL_JoystickGetGUIDString(SDL_JoystickGUID guid, char *pszGUID, int cbGUID);
int SDL_IsGameController(int joystick_index);
SDL_GameController *SDL_GameControllerOpen(int joystick_index);
void SDL_GameControllerClose(SDL_GameController *gamecontroller);
SDL_GameController *SDL_GameControllerFromInstanceID(SDL_JoystickID joyid);
SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController *gamecontroller);
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick *joystick);
Uint8 SDL_GameControllerGetButton(SDL_GameController *gamecontroller, SDL_GameControllerButton button);
Sint16 SDL_GameControllerGetAxis(SDL_GameController *gamecontroller, SDL_GameControllerAxis axis);
SDL_GameControllerButton SDL_GameControllerGetButtonFromString(const char *pchString);
const char *SDL_GameControllerGetStringForButton(SDL_GameControllerButton button);

/* ---- Events ---- */

enum
{
	SDL_QUIT = 0x100,
	SDL_WINDOWEVENT = 0x200,
	SDL_KEYDOWN = 0x300,
	SDL_KEYUP = 0x301,
	SDL_MOUSEMOTION = 0x400,
	SDL_MOUSEBUTTONDOWN = 0x401,
	SDL_MOUSEBUTTONUP = 0x402,
	SDL_CONTROLLERDEVICEADDED = 0x653,
	SDL_CONTROLLERDEVICEREMOVED = 0x654,
	SDL_CONTROLLERBUTTONDOWN = 0x651,
	SDL_CONTROLLERBUTTONUP = 0x652
};

typedef struct SDL_Keysym
{
	SDL_Scancode scancode;
	SDL_Keycode sym;
	Uint16 mod;
} SDL_Keysym;

typedef struct SDL_KeyboardEvent
{
	Uint32 type;
	Uint8 repeat;
	SDL_Keysym keysym;
} SDL_KeyboardEvent;

typedef struct SDL_MouseMotionEvent
{
	Uint32 type;
	Sint32 xrel;
	Sint32 yrel;
} SDL_MouseMotionEvent;

typedef struct SDL_ControllerDeviceEvent
{
	Uint32 type;
	Sint32 which;
} SDL_ControllerDeviceEvent;

typedef struct SDL_ControllerButtonEvent
{
	Uint32 type;
	SDL_JoystickID which;
	Uint8 button;
} SDL_ControllerButtonEvent;

typedef union SDL_Event
{
	Uint32 type;
	SDL_KeyboardEvent key;
	SDL_MouseMotionEvent motion;
	SDL_ControllerDeviceEvent cdevice;
	SDL_ControllerButtonEvent cbutton;
} SDL_Event;

int SDL_PollEvent(SDL_Event *event);

/* ---- Audio ---- */

#define AUDIO_S16SYS 0x8010

typedef struct SDL_AudioSpec
{
	int freq;
	SDL_AudioFormat format;
	Uint8 channels;
	Uint16 samples;
	void (*callback)(void *userdata, Uint8 *stream, int len);
	void *userdata;
} SDL_AudioSpec;

SDL_AudioDeviceID SDL_OpenAudioDevice(const char *device, int iscapture, const SDL_AudioSpec *desired,
	SDL_AudioSpec *obtained, int allowed_changes);
void SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on);
int SDL_QueueAudio(SDL_AudioDeviceID dev, const void *data, Uint32 len);
Uint32 SDL_GetQueuedAudioSize(SDL_AudioDeviceID dev);
void SDL_ClearQueuedAudio(SDL_AudioDeviceID dev);
void SDL_CloseAudioDevice(SDL_AudioDeviceID dev);

/* ---- Timers ---- */

uint64_t SDL_GetPerformanceCounter(void);
uint64_t SDL_GetPerformanceFrequency(void);
void SDL_Delay(Uint32 ms);

#ifdef __cplusplus
}
#endif

#endif
