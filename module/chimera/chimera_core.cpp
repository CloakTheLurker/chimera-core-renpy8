/* chimera_core.cpp - the core's calls: what Chimera asks of the machine, and
 * the machine's frame.
 *
 * Init starts Ren'Py on the project's game folder (the mounted zip) inside a
 * single-threaded Python 3.12 and Ren'Py 8.5 runtime built into the core. The
 * game runs on its own cooperative thread; it parks at the end of each frame
 * in the built-in module `chimera` (frame_yield), and FrameAdvance advances
 * the fixed clock one step, delivers that frame's input events and the timer
 * callbacks due, then wakes the game thread and waits for it to park again.
 * At the park the core reads the picture back from OSMesa's buffer with
 * glReadPixels (shown or not) and mixes one frame's share of audio.
 */
#include <Python.h>

#include <SDL2/SDL.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <emulibc.h>
#include <waterbox_settings.h>
#include <waterbox_slots.h>

#include "chimera_core.h"
#include "gl-bridge.h"

#ifdef CHIMERA_GUEST
/* std::call_once ABI bridge. The Alpine LLVM objects were compiled against a
 * libstdc++ with _GLIBCXX_HAVE_TLS (thread-local __once_callable and
 * __once_call); the guest sysroot's libstdc++ was built without TLS and its
 * __once_proxy uses the global __once_functor and a lock pointer. The
 * non-TLS _Prepare_execution calls __set_once_functor_lock_ptr around its
 * pthread_once, so that pointer (not the global functor, which stays set
 * after a repeat call_once) identifies the non-TLS form. The linker wraps
 * __once_proxy and __set_once_functor_lock_ptr. */
namespace std {
__thread void *__once_callable = nullptr;
__thread void (*__once_call)() = nullptr;
}
static void *bridge_once_lock_ptr;

extern "C" void __real__ZSt27__set_once_functor_lock_ptrPSt11unique_lockISt5mutexE(void *);
extern "C" void __wrap__ZSt27__set_once_functor_lock_ptrPSt11unique_lockISt5mutexE(void *ptr)
{
	bridge_once_lock_ptr = ptr;
	__real__ZSt27__set_once_functor_lock_ptrPSt11unique_lockISt5mutexE(ptr);
}

extern "C" void __real___once_proxy(void);
extern "C" void __wrap___once_proxy(void)
{
	if (bridge_once_lock_ptr) {
		bridge_once_lock_ptr = nullptr;
		__real___once_proxy();
		return;
	}
	if (!std::__once_call)
		return;
	auto call = std::__once_call;
	struct Clear {
		~Clear()
		{
			std::__once_call = nullptr;
			std::__once_callable = nullptr;
		}
	} clear;
	call();
}
#endif

extern "C" {
void init_librenpy(void);
PyMODINIT_FUNC PyInit_chimera(void);

void RPS_chimera_mix(float *stream, int frames);
int RPS_get_sample_rate(void);

/* SDL helpers of patches/sdl2-chimera.diff */
void SDL_ChimeraKey(int down, int scancode, const char *text);
void SDL_ChimeraMouseMove(int x, int y);
void SDL_ChimeraMouseButton(int button, int down);
void SDL_ChimeraMouseWheel(int y);
void SDL_ChimeraFocus(void);
void SDL_ChimeraTimerTick(void);

/* OSMesa entry points, declared rather than included to keep its GL header
 * away from SDL's. */
typedef struct OSMesaContextRec *OSMesaContext;
void *OSMesaGetProcAddress(const char *name);
OSMesaContext OSMesaCreateContextAttribs(const int *attribList, OSMesaContext sharelist);
int OSMesaMakeCurrent(OSMesaContext ctx, void *buffer, unsigned int type, int width, int height);
void OSMesaDestroyContext(OSMesaContext ctx);

/* Chimera's GL bridge (waterbox/gl-bridge): generated guest wrappers that
 * send Ren'Py's GL calls to the host's context when the project asks for
 * hardware drawing. */
bool chimera_gl_install(chimera_gl_bridge_fn bridge);
void *chimera_gl_lookup(const char *name);
uint64_t chimera_gl_context_id(void);
}

/* this core's windows in Chimera's Emulator menu: miniBox's ready-made ones */
#define WBX_WINDOWS_IMPLEMENTATION
#include <waterbox_windows.h>

/* machine specification 3 (miniBox's docs/MACHINE-SPEC.md): LLVM/llvmpipe
 * maps code pages with address hints, and version 3 keeps a hint only where
 * the pages are free. */
extern "C" {
__attribute__((visibility("default"))) __attribute__((used)) extern const unsigned int __wbx_machine_spec;
__attribute__((visibility("default"))) __attribute__((used)) const unsigned int __wbx_machine_spec = 3;
}

/* ---- input definitions (generated from waterbox.config) ---------------- */
enum InputKind { IN_MOUSE, IN_WHEEL, IN_KEY };
struct InputDef { int kind; int code; uint32_t lower; uint32_t upper; };
#include "chimera_inputs.h"

/* ---- state -------------------------------------------------------------- */
struct ChimeraState g_state;
/* Chimera's drawing switch, in no savestate: a Turbo seek turns it off, and a
 * state stored on the way must be the bytes of one stored while playing. */
ECL_INVISIBLE uint32_t chimera_render_enabled = 1;
/* The GPU bridge's callback and the screen framebuffer are host-side state:
 * not part of the machine's savestate. */
ECL_INVISIBLE static uint64_t g_gpu_bridge_cb;
ECL_INVISIBLE static int g_gl_bridge;
ECL_INVISIBLE static unsigned int g_gl_screen_fbo;
ECL_INVISIBLE static unsigned int g_gl_screen_rb;
ECL_INVISIBLE static unsigned int g_gl_screen_ds;
ECL_INVISIBLE static int g_state_loaded;
static char load_error_buf[512];
static int started_once = 0;
static int focus_sent = 0;
static uint64_t futex_seq_dummy = 0;

static void set_load_error(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(load_error_buf, sizeof load_error_buf, fmt, ap);
	va_end(ap);
}

/* ---- futex handshake ---------------------------------------------------- */
static void futex_wait_u32(volatile uint32_t *addr, uint32_t val)
{
	syscall(202, (void *)addr, 0 /* FUTEX_WAIT */, val, (void *)0, (void *)0, 0);
}

static void futex_wake_u32(volatile uint32_t *addr, int n)
{
	syscall(202, (void *)addr, 1 /* FUTEX_WAKE */, n, (void *)0, (void *)0, 0);
}

/* ---- GL readback -------------------------------------------------------- */
typedef void (*PFN_glReadPixels)(int, int, int, int, unsigned int, unsigned int, void *);
typedef void (*PFN_glGetIntegerv)(unsigned int, int *);
typedef void (*PFN_glBindFramebuffer)(unsigned int, unsigned int);
typedef void (*PFN_glBindBuffer)(unsigned int, unsigned int);
typedef void (*PFN_glPixelStorei)(unsigned int, int);
typedef void (*PFN_glFinish)(void);

static PFN_glReadPixels p_glReadPixels = nullptr;
static PFN_glGetIntegerv p_glGetIntegerv = nullptr;
static PFN_glBindFramebuffer p_glBindFramebuffer = nullptr;
static PFN_glBindBuffer p_glBindBuffer = nullptr;
static PFN_glPixelStorei p_glPixelStorei = nullptr;
static PFN_glFinish p_glFinish = nullptr;

/* Redirects OpenGL's default framebuffer (0) to the framebuffer the core
 * creates for the host bridge, which has no default framebuffer of its own. */
static void bridge_bind_framebuffer(unsigned int target, unsigned int fbo)
{
	static PFN_glBindFramebuffer real;
	if (!real)
		real = (PFN_glBindFramebuffer)chimera_gl_lookup("glBindFramebuffer");
	if (!real)
		return;
	if (g_gl_screen_fbo && fbo == 0)
		fbo = g_gl_screen_fbo;
	real(target, fbo);
}

/* OSMesa entry points are wrapped so SDL's dummy driver makes no OSMesa
 * context while the GPU bridge is active, and its GL lookups return the
 * bridge wrappers instead. */
extern "C" {
OSMesaContext __real_OSMesaCreateContextAttribs(const int *attribList, OSMesaContext sharelist);
int __real_OSMesaMakeCurrent(OSMesaContext ctx, void *buffer, unsigned int type, int width, int height);
void __real_OSMesaDestroyContext(OSMesaContext ctx);
void *__real_OSMesaGetProcAddress(const char *name);

OSMesaContext __wrap_OSMesaCreateContextAttribs(const int *attribList, OSMesaContext sharelist)
{
	static char fake_context;
	if (g_gl_bridge)
		return (OSMesaContext)&fake_context;
	return __real_OSMesaCreateContextAttribs(attribList, sharelist);
}

int __wrap_OSMesaMakeCurrent(OSMesaContext ctx, void *buffer, unsigned int type, int width, int height)
{
	if (g_gl_bridge)
		return 1;
	return __real_OSMesaMakeCurrent(ctx, buffer, type, width, height);
}

void __wrap_OSMesaDestroyContext(OSMesaContext ctx)
{
	if (!g_gl_bridge)
		__real_OSMesaDestroyContext(ctx);
}

void *__wrap_OSMesaGetProcAddress(const char *name)
{
	if (!g_gl_bridge)
		return __real_OSMesaGetProcAddress(name);
	if (strcmp(name, "glBindFramebuffer") == 0)
		return (void *)bridge_bind_framebuffer;
	return chimera_gl_lookup(name);
}
}

#define GL_READ_FRAMEBUFFER 0x8CA9u
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAAu
#define GL_FRAMEBUFFER 0x8D40u
#define GL_PIXEL_PACK_BUFFER 0x88EBu
#define GL_PIXEL_PACK_BUFFER_BINDING 0x88EDu
#define GL_PACK_ALIGNMENT 0x0D05u
#define GL_PACK_ROW_LENGTH 0x0D02u
#define GL_BGRA 0x80E1u
#define GL_UNSIGNED_BYTE 0x1401u
#define GL_RENDERBUFFER 0x8D41u
#define GL_COLOR_ATTACHMENT0 0x8CE0u
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821Au
#define GL_RGBA8 0x8058u
#define GL_DEPTH24_STENCIL8 0x88F0u
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5u

typedef void (*PFN_glGenFramebuffers)(int, unsigned int *);
typedef void (*PFN_glGenRenderbuffers)(int, unsigned int *);
typedef void (*PFN_glBindRenderbuffer)(unsigned int, unsigned int);
typedef void (*PFN_glRenderbufferStorage)(unsigned int, unsigned int, int, int);
typedef void (*PFN_glFramebufferRenderbuffer)(unsigned int, unsigned int, unsigned int, unsigned int);
typedef unsigned int (*PFN_glCheckFramebufferStatus)(unsigned int);
typedef unsigned char (*PFN_glIsFramebuffer)(unsigned int);
typedef unsigned char (*PFN_glIsRenderbuffer)(unsigned int);

/* Makes the framebuffer Ren'Py's default framebuffer is redirected to. The
 * bridge's surfaceless context has no framebuffer 0, so the screen is a
 * renderbuffer here, large enough for the core's picture capacity. */
static int bridge_init_screen(void)
{
	PFN_glGenFramebuffers gen_framebuffers;
	PFN_glGenRenderbuffers gen_renderbuffers;
	PFN_glBindFramebuffer bind_framebuffer;
	PFN_glBindRenderbuffer bind_renderbuffer;
	PFN_glRenderbufferStorage renderbuffer_storage;
	PFN_glFramebufferRenderbuffer framebuffer_renderbuffer;
	PFN_glCheckFramebufferStatus check_status;
	PFN_glIsFramebuffer is_framebuffer;
	PFN_glIsRenderbuffer is_renderbuffer;
	unsigned int fbo = g_gl_screen_fbo, rb = g_gl_screen_rb, ds = g_gl_screen_ds;

	gen_framebuffers = (PFN_glGenFramebuffers)chimera_gl_lookup("glGenFramebuffers");
	gen_renderbuffers = (PFN_glGenRenderbuffers)chimera_gl_lookup("glGenRenderbuffers");
	bind_framebuffer = (PFN_glBindFramebuffer)chimera_gl_lookup("glBindFramebuffer");
	bind_renderbuffer = (PFN_glBindRenderbuffer)chimera_gl_lookup("glBindRenderbuffer");
	renderbuffer_storage = (PFN_glRenderbufferStorage)chimera_gl_lookup("glRenderbufferStorage");
	framebuffer_renderbuffer = (PFN_glFramebufferRenderbuffer)chimera_gl_lookup("glFramebufferRenderbuffer");
	check_status = (PFN_glCheckFramebufferStatus)chimera_gl_lookup("glCheckFramebufferStatus");
	is_framebuffer = (PFN_glIsFramebuffer)chimera_gl_lookup("glIsFramebuffer");
	is_renderbuffer = (PFN_glIsRenderbuffer)chimera_gl_lookup("glIsRenderbuffer");
	if (!gen_framebuffers || !gen_renderbuffers || !bind_framebuffer ||
	    !bind_renderbuffer || !renderbuffer_storage || !framebuffer_renderbuffer ||
	    !check_status)
		return 0;

	/* After a state load the host context may be new: names up to the
	 * restored marks exist as empty stand-ins, so reuse our old names when
	 * they are still there (keeps Ren'Py's restored default_fbo name equal
	 * to the screen framebuffer). */
	if (!fbo || !is_framebuffer || !is_framebuffer(fbo))
		gen_framebuffers(1, &fbo);
	if (!rb || !is_renderbuffer || !is_renderbuffer(rb))
		gen_renderbuffers(1, &rb);
	if (!ds || !is_renderbuffer || !is_renderbuffer(ds))
		gen_renderbuffers(1, &ds);

	bind_framebuffer(GL_FRAMEBUFFER, fbo);
	bind_renderbuffer(GL_RENDERBUFFER, rb);
	renderbuffer_storage(GL_RENDERBUFFER, GL_RGBA8, CHIMERA_MAX_WIDTH, CHIMERA_MAX_HEIGHT);
	framebuffer_renderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	bind_renderbuffer(GL_RENDERBUFFER, ds);
	renderbuffer_storage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, CHIMERA_MAX_WIDTH, CHIMERA_MAX_HEIGHT);
	framebuffer_renderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, ds);
	if (check_status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "chimera gl: screen framebuffer is not complete\n");
		return 0;
	}
	g_gl_screen_fbo = fbo;
	g_gl_screen_rb = rb;
	g_gl_screen_ds = ds;
	return 1;
}

static void load_gl_funcs(void)
{
	if (p_glReadPixels)
		return;
	p_glReadPixels = (PFN_glReadPixels)OSMesaGetProcAddress("glReadPixels");
	p_glGetIntegerv = (PFN_glGetIntegerv)OSMesaGetProcAddress("glGetIntegerv");
	p_glBindFramebuffer = (PFN_glBindFramebuffer)OSMesaGetProcAddress("glBindFramebuffer");
	p_glBindBuffer = (PFN_glBindBuffer)OSMesaGetProcAddress("glBindBuffer");
	p_glPixelStorei = (PFN_glPixelStorei)OSMesaGetProcAddress("glPixelStorei");
	p_glFinish = (PFN_glFinish)OSMesaGetProcAddress("glFinish");
}

static void readback_picture(void)
{
	SDL_Window *win = SDL_GL_GetCurrentWindow();
	if (!win || !g_state.picture)
		return;
	int w = 0, h = 0;
	SDL_GL_GetDrawableSize(win, &w, &h);
	if (w <= 0 || h <= 0)
		return;
	if (w > CHIMERA_MAX_WIDTH)
		w = CHIMERA_MAX_WIDTH;
	if (h > CHIMERA_MAX_HEIGHT)
		h = CHIMERA_MAX_HEIGHT;
	load_gl_funcs();
	if (!p_glReadPixels)
		return;
	g_state.video_w = (uint32_t)w;
	g_state.video_h = (uint32_t)h;

	int read_fb = 0, pack_buffer = 0, pack_alignment = 4, pack_row_length = 0;
	if (p_glGetIntegerv) {
		p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
		p_glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
		p_glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment);
		p_glGetIntegerv(GL_PACK_ROW_LENGTH, &pack_row_length);
	}
	if (p_glBindFramebuffer)
		p_glBindFramebuffer(GL_READ_FRAMEBUFFER, g_gl_bridge ? g_gl_screen_fbo : 0);
	if (p_glBindBuffer)
		p_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	if (p_glPixelStorei) {
		p_glPixelStorei(GL_PACK_ALIGNMENT, 4);
		p_glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	}
	p_glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, g_state.picture);
	if (p_glPixelStorei) {
		p_glPixelStorei(GL_PACK_ROW_LENGTH, pack_row_length);
		p_glPixelStorei(GL_PACK_ALIGNMENT, pack_alignment);
	}
	if (p_glBindBuffer)
		p_glBindBuffer(GL_PIXEL_PACK_BUFFER, pack_buffer);
	if (p_glBindFramebuffer)
		p_glBindFramebuffer(GL_READ_FRAMEBUFFER,
			(g_gl_bridge && read_fb == 0) ? (int)g_gl_screen_fbo : read_fb);

	if (!chimera_render_enabled)
		return;
	/* OpenGL rows run bottom to top; the picture is opaque and top row first */
	uint32_t *p = g_state.picture;
#if defined(__SSE2__)
	const __m128i alpha = _mm_set1_epi32((int)0xFF000000u);
	for (int y = 0; y < h / 2; y++) {
		uint32_t *a = p + (size_t)y * w;
		uint32_t *b = p + (size_t)(h - 1 - y) * w;
		int x = 0;
		for (; x + 4 <= w; x += 4) {
			__m128i va = _mm_loadu_si128((const __m128i *)(a + x));
			__m128i vb = _mm_loadu_si128((const __m128i *)(b + x));
			_mm_storeu_si128((__m128i *)(a + x), _mm_or_si128(vb, alpha));
			_mm_storeu_si128((__m128i *)(b + x), _mm_or_si128(va, alpha));
		}
		for (; x < w; x++) {
			uint32_t t = a[x];
			a[x] = b[x] | 0xFF000000u;
			b[x] = t | 0xFF000000u;
		}
	}
	if (h & 1) {
		uint32_t *m = p + (size_t)(h / 2) * w;
		int x = 0;
		for (; x + 4 <= w; x += 4) {
			__m128i vm = _mm_loadu_si128((const __m128i *)(m + x));
			_mm_storeu_si128((__m128i *)(m + x), _mm_or_si128(vm, alpha));
		}
		for (; x < w; x++)
			m[x] |= 0xFF000000u;
	}
#else
	for (int y = 0; y < h / 2; y++) {
		uint32_t *a = p + (size_t)y * w;
		uint32_t *b = p + (size_t)(h - 1 - y) * w;
		for (int x = 0; x < w; x++) {
			uint32_t t = a[x];
			a[x] = b[x] | 0xFF000000u;
			b[x] = t | 0xFF000000u;
		}
	}
	if (h & 1) {
		uint32_t *m = p + (size_t)(h / 2) * w;
		for (int x = 0; x < w; x++)
			m[x] |= 0xFF000000u;
	}
#endif
}

/* ---- audio -------------------------------------------------------------- */
static void mix_audio_frame(void)
{
	uint32_t fps = g_state.fps ? g_state.fps : 60;
	uint64_t f = g_state.frame_count;
	if (f == 0) {
		g_state.audio_frames = 0;
		return;
	}
	uint64_t a = (f * CHIMERA_AUDIO_RATE) / fps;
	uint64_t b = ((f - 1) * CHIMERA_AUDIO_RATE) / fps;
	int frames = (int)(a - b);
	if (frames < 0)
		frames = 0;
	if (frames > CHIMERA_MAX_AUDIO_FRAMES)
		frames = CHIMERA_MAX_AUDIO_FRAMES;
	float mix[CHIMERA_MAX_AUDIO_FRAMES * 2];
	if (frames > 0) {
		memset(mix, 0, (size_t)frames * 2 * sizeof(float));
		/* RPS_get_sample_rate is 0 until Ren'Py's audio has initialized */
		int ready = RPS_get_sample_rate() > 0;
		if (ready)
			RPS_chimera_mix(mix, frames);
		for (int i = 0; i < frames * 2; i++) {
			float v = mix[i];
			if (v > 1.0f)
				v = 1.0f;
			if (v < -1.0f)
				v = -1.0f;
			int32_t s = (int32_t)(v * 32768.0f);
			if (s > 32767)
				s = 32767;
			if (s < -32768)
				s = -32768;
			g_state.audio[i] = (int16_t)s;
		}
	}
	g_state.audio_frames = (uint32_t)frames;
}

/* called on the game thread when Ren'Py has nothing to do until the next
 * frame (event_wait / idle): read back and mix this frame, then park */
static void park_work(void)
{
	if (!focus_sent) {
		focus_sent = 1;
		SDL_ChimeraFocus();
	}
	readback_picture();
	if (g_state.frame_count > 0 && g_state.audio_mixed_frame != g_state.frame_count) {
		g_state.audio_mixed_frame = g_state.frame_count;
		mix_audio_frame();
	}
}

void chimera_frame_yield(void)
{
	/* called from Python (with the GIL) on the game thread */
	if (g_state.in_frame || g_state.game_init_done == 0)
		park_work();
	/* read the sequence before saying "parked": FrameAdvance can change it
	 * as soon as parked is seen, and a sequence read after that would wait
	 * for the next frame that never comes */
	uint32_t seq = g_state.wake_seq;
	__sync_synchronize();
	g_state.parked = 1;
	futex_wake_u32(&g_state.parked, 1);
	while (g_state.wake_seq == seq) {
		futex_wait_u32(&g_state.wake_seq, seq);
	}
	__sync_synchronize();
}

/* ---- input -------------------------------------------------------------- */
static int modifier_index(int i)
{
	if (kInputs[i].kind != IN_KEY)
		return 0;
	int sc = kInputs[i].code;
	return sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT ||
		sc == SDL_SCANCODE_LCTRL || sc == SDL_SCANCODE_RCTRL ||
		sc == SDL_SCANCODE_LALT || sc == SDL_SCANCODE_RALT;
}

static int held_code(int sc)
{
	for (int i = 0; i < CHIMERA_INPUT_COUNT; i++) {
		if (kInputs[i].kind == IN_KEY && kInputs[i].code == sc)
			return g_state.buttons[i] != 0;
	}
	return 0;
}

static int utf8_encode(uint32_t cp, char *out)
{
	if (!cp)
		return 0;
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

static void send_key(const InputDef &def, int pressed)
{
	char text[8];
	int n = 0;
	if (pressed && def.lower) {
		int shift = held_code(SDL_SCANCODE_LSHIFT) || held_code(SDL_SCANCODE_RSHIFT);
		int ctrl = held_code(SDL_SCANCODE_LCTRL) || held_code(SDL_SCANCODE_RCTRL);
		int alt = held_code(SDL_SCANCODE_LALT) || held_code(SDL_SCANCODE_RALT);
		if (!ctrl && !alt) {
			int letter = def.lower >= 'a' && def.lower <= 'z';
			if (letter && g_state.caps_lock)
				shift = !shift;
			uint32_t cp = shift ? def.upper : def.lower;
			n = utf8_encode(cp, text);
			text[n] = 0;
		}
	}
	SDL_ChimeraKey(pressed, def.code, n ? text : nullptr);
}

static void inject_inputs(void)
{
	/* the mouse's place first, as a desktop sends motion before its buttons */
	int vw = g_state.video_w ? (int)g_state.video_w : 1280;
	int vh = g_state.video_h ? (int)g_state.video_h : 720;
	int ax = g_state.axes[0];
	int ay = g_state.axes[1];
	if (ax < 0) ax = 0;
	if (ax > 65535) ax = 65535;
	if (ay < 0) ay = 0;
	if (ay > 65535) ay = 65535;
	int mx = (int)((int64_t)ax * vw / 65536);
	int my = (int)((int64_t)ay * vh / 65536);
	if (!g_state.mouse_known || mx != g_state.mouse_x || my != g_state.mouse_y) {
		g_state.mouse_known = 1;
		g_state.mouse_x = mx;
		g_state.mouse_y = my;
		SDL_ChimeraMouseMove(mx, my);
	}

	/* four passes: releases of others, releases of modifiers, presses of
	 * modifiers, presses of others - so Shift and A in one frame type "A" */
	for (int pass = 0; pass < 4; pass++) {
		int press = pass >= 2;
		int mods = (pass == 1 || pass == 2);
		for (int i = 0; i < CHIMERA_INPUT_COUNT; i++) {
			const InputDef &def = kInputs[i];
			int is_mod = modifier_index(i);
			if (is_mod != mods)
				continue;
			int want = g_state.buttons[i] != 0;
			if (def.kind == IN_WHEEL) {
				if (press && want)
					SDL_ChimeraMouseWheel(def.code);
				g_state.prev_buttons[i] = (uint8_t)want;
				continue;
			}
			int have = g_state.prev_buttons[i] != 0;
			if (want == have || want != press)
				continue;
			g_state.prev_buttons[i] = (uint8_t)want;
			if (def.kind == IN_KEY) {
				if (def.code == SDL_SCANCODE_CAPSLOCK && want)
					g_state.caps_lock = !g_state.caps_lock;
				send_key(def, want);
			} else if (def.kind == IN_MOUSE) {
				SDL_ChimeraMouseButton(def.code, want);
			}
		}
	}
	for (int i = 0; i < CHIMERA_MAX_AXES; i++)
		g_state.prev_axes[i] = g_state.axes[i];
}

/* ---- the game thread: Python and Ren'Py --------------------------------- */
static void *game_thread_main(void *arg)
{
	(void)arg;
	PyStatus status;
	PyPreConfig preconfig;
	PyPreConfig_InitPythonConfig(&preconfig);
	preconfig.utf8_mode = 1;
	preconfig.use_environment = 0;
	status = Py_PreInitialize(&preconfig);
	if (PyStatus_Exception(status)) {
		set_load_error("error.game_init_failed");
		goto done;
	}
	init_librenpy();
	if (PyImport_AppendInittab("chimera", PyInit_chimera) == -1) {
		set_load_error("error.game_init_failed");
		goto done;
	}
	{
		PyConfig config;
		PyConfig_InitPythonConfig(&config);
		config.isolated = 1;
		config.use_environment = 0;
		config.site_import = 0;
		config.user_site_directory = 0;
		config.write_bytecode = 0;
		config.install_signal_handlers = 0;
		config.parse_argv = 0;
		config.use_hash_seed = 1;
		config.hash_seed = 0x5EED1234;
		PyConfig_SetBytesString(&config, &config.program_name, "game");
		PyConfig_SetString(&config, &config.home, L"/py");
		PyConfig_SetString(&config, &config.prefix, L"/py");
		PyConfig_SetString(&config, &config.exec_prefix, L"/py");
		PyWideStringList_Append(&config.module_search_paths, L"/");
		PyWideStringList_Append(&config.module_search_paths, L"/py/lib/python3.12");
		PyWideStringList_Append(&config.module_search_paths, L"/py/lib/python3.12/site-packages");
		config.module_search_paths_set = 1;
		status = Py_InitializeFromConfig(&config);
		PyConfig_Clear(&config);
		if (PyStatus_Exception(status)) {
			set_load_error("error.game_init_failed");
			goto done;
		}
	}
	{
		static const char bootstrap[] =
			"import sys, importlib.machinery, importlib.util\n"
			"class _BuiltinSubmoduleImporter:\n"
			"    @staticmethod\n"
			"    def find_spec(fullname, path=None, target=None):\n"
			"        if path is None or '.' not in fullname:\n"
			"            return None\n"
			"        if fullname not in sys.builtin_module_names:\n"
			"            return None\n"
			"        i = importlib.machinery.BuiltinImporter\n"
			"        return importlib.util.spec_from_loader(fullname, i, origin=i._ORIGIN)\n"
			"sys.meta_path.append(_BuiltinSubmoduleImporter())\n"
			"import os, chimera\n"
			"os.urandom = chimera.urandom\n"
			"sys.argv = ['game', '/']\n"
			"sys.path.insert(0, '/')\n"
			"import renpy\n"
			"import runpy\n"
			"runpy.run_path('/renpy.py', run_name='__main__')\n";
		int r = PyRun_SimpleString(bootstrap);
		if (r != 0) {
			if (PyErr_Occurred())
				PyErr_Print();
			if (!g_state.game_done)
				set_load_error("error.game_init_failed");
		}
	}
done:
	g_state.game_done = 1;
	g_state.game_init_done = 1;
	g_state.parked = 1;
	__sync_synchronize();
	futex_wake_u32(&g_state.parked, 1);
	return nullptr;
}

/* ---- Chimera's calls ---------------------------------------------------- */
extern "C" {

ECL_EXPORT int Init(void)
{
	load_error_buf[0] = 0;
	if (started_once) {
		snprintf(load_error_buf, sizeof load_error_buf, "error.already_running");
		return 0;
	}
	memset(&g_state, 0, sizeof g_state);
	started_once = 1;
	focus_sent = 0;
	g_state.entropy_state = 0x4368696d65726121ull;
	chimera_render_enabled = 1;
	g_state.fps = 60;
	g_state.start_time = 946684800;
	g_state.game_fd = -1;
	g_state.axes[0] = 32768;
	g_state.axes[1] = 32768;
	g_state.drawing_code = 1;
	g_state.texture_filter = 0;
	g_state.max_anisotropy = 1;

	char v[64];
	if (chimera_setting_str("frameRate", v, sizeof v)) {
		long f = strtol(v, nullptr, 10);
		if (f == 30 || f == 50 || f == 60 || f == 120 || f == 144)
			g_state.fps = (uint32_t)f;
	}
	long st = chimera_setting_long("startTime", 946684800L);
	if (st < 0)
		st = 0;
	g_state.start_time = (int32_t)st;
	if (chimera_setting_str("drawingCode", v, sizeof v))
		g_state.drawing_code = strcmp(v, "Baseline") == 0 ? 0 : 1;
	if (chimera_setting_str("textureFilter", v, sizeof v)) {
		if (strcasecmp(v, "Bilinear") == 0)
			g_state.texture_filter = 1;
		else if (strcasecmp(v, "Nearest") == 0)
			g_state.texture_filter = 2;
		else
			g_state.texture_filter = 0;
	}
	if (chimera_setting_str("anisotropicFiltering", v, sizeof v))
		g_state.max_anisotropy = strcasecmp(v, "On") == 0 ? 16 : 1;

	/* controlled environment: nothing of the host, fixed locale and UTC */
	setenv("HOME", "/user", 1);
	setenv("TZ", "UTC0", 1);
	tzset();
	setenv("PYTHONHASHSEED", "0", 1);
	setenv("PYTHONIOENCODING", "utf-8", 1);
	setenv("RENPY_PLATFORM", "linux-x86_64", 1);
	setenv("RENPY_DISABLE_BACKUPS", "I take responsibility for this.", 1);
	setenv("SDL_VIDEODRIVER", "dummy", 1);
	setenv("SDL_AUDIODRIVER", "dummy", 1);

	chimera_vfs_reset();

	char slot[512] = "";
	if (chimera_slot_count("game") > 0)
		chimera_slot_name("game", 0, slot, sizeof slot);
	if (!slot[0]) {
		uint8_t *data = nullptr;
		size_t size = 0;
		if (chimera_host_read_file("rom.name", &data, &size)) {
			size_t n = size < sizeof slot - 1 ? size : sizeof slot - 1;
			memcpy(slot, data, n);
			slot[n] = 0;
			free(data);
			while (n && (slot[n - 1] == '\n' || slot[n - 1] == '\r' || slot[n - 1] == ' '))
				slot[--n] = 0;
		}
	}
	if (!slot[0])
		strcpy(slot, "game");
	if (!chimera_vfs_init_game(slot)) {
		snprintf(load_error_buf, sizeof load_error_buf, "%s", chimera_vfs_load_error());
		return 0;
	}
	char gen_err[256] = "";
	if (!chimera_vfs_scan_generation(gen_err, sizeof gen_err)) {
		snprintf(load_error_buf, sizeof load_error_buf, "%s", gen_err);
		return 0;
	}
	if (!chimera_vfs_seed_savedata()) {
		snprintf(load_error_buf, sizeof load_error_buf, "%s", chimera_vfs_load_error());
		return 0;
	}

	g_state.picture = (uint32_t *)alloc_invisible((size_t)CHIMERA_MAX_WIDTH * CHIMERA_MAX_HEIGHT * 4);
	if (!g_state.picture) {
		snprintf(load_error_buf, sizeof load_error_buf, "error.no_picture_memory");
		return 0;
	}

	g_gl_bridge = 0;
	g_gl_screen_fbo = 0;
	g_gl_screen_rb = 0;
	g_gl_screen_ds = 0;
	g_state_loaded = 0;
	if (g_gpu_bridge_cb && chimera_gl_install((chimera_gl_bridge_fn)g_gpu_bridge_cb)) {
		g_gl_bridge = 1;
		if (!bridge_init_screen())
			g_gl_bridge = 0;
	}

	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 8 * 1024 * 1024);
	pthread_t th;
	g_state.game_init_done = 0;
	g_state.game_done = 0;
	if (pthread_create(&th, &attr, game_thread_main, nullptr) != 0) {
		pthread_attr_destroy(&attr);
		snprintf(load_error_buf, sizeof load_error_buf, "error.game_init_failed");
		return 0;
	}
	pthread_attr_destroy(&attr);
	pthread_detach(th);

	/* wait until the game is up and parked at its first frame boundary */
	while (!g_state.game_init_done) {
		if (g_state.parked) {
			__sync_synchronize();
			break;
		}
		futex_wait_u32(&g_state.parked, 0);
	}
	while (!g_state.parked)
		futex_wait_u32(&g_state.parked, 0);
	g_state.parked = 0;
	if (load_error_buf[0] || g_state.game_done) {
		if (!load_error_buf[0])
			snprintf(load_error_buf, sizeof load_error_buf, "error.game_init_failed");
		return 0;
	}
	g_state.game_started = 1;
	return 1;
}

ECL_EXPORT const char *GetLoadError(void)
{
	return load_error_buf;
}

ECL_EXPORT void SetGpuBridge(uint64_t dispatch)
{
	g_gpu_bridge_cb = dispatch;
}

ECL_EXPORT void StateLoaded(void)
{
	g_state_loaded = 1;
}

ECL_EXPORT void SetButton(int32_t index, int32_t state)
{
	if (index >= 0 && index < CHIMERA_INPUT_COUNT)
		g_state.buttons[index] = state ? 1 : 0;
}

ECL_EXPORT void SetAxis(int32_t index, int32_t value)
{
	if (index >= 0 && index < CHIMERA_MAX_AXES)
		g_state.axes[index] = value;
}

ECL_EXPORT void SetRenderingEnabled(int on)
{
	chimera_render_enabled = on != 0;
}

ECL_EXPORT void FrameAdvance(uint64_t packed)
{
	(void)packed;
	if (!g_state.game_started || g_state.game_done)
		return;
	g_state.frame_count++;
	g_state.in_frame = 1;
	inject_inputs();
	SDL_ChimeraTimerTick();
	g_state.wake_seq++;
	__sync_synchronize();
	futex_wake_u32(&g_state.wake_seq, 1);
	while (!g_state.parked)
		futex_wait_u32(&g_state.parked, 0);
	g_state.parked = 0;
}

ECL_EXPORT uint32_t *GetVideoBgra(void)
{
	return g_state.picture;
}

ECL_EXPORT int GetVideoWidth(void)
{
	return (int)g_state.video_w;
}

ECL_EXPORT int GetVideoHeight(void)
{
	return (int)g_state.video_h;
}

ECL_EXPORT int16_t *GetAudio(void)
{
	return g_state.audio;
}

ECL_EXPORT int GetAudioSampleCount(void)
{
	return (int)g_state.audio_frames;
}

ECL_EXPORT int InputWasRead(void)
{
	return 1;
}

ECL_EXPORT int GetVsyncNumerator(void)
{
	return g_state.fps ? (int)g_state.fps : 60;
}

ECL_EXPORT int GetVsyncDenominator(void)
{
	return 1;
}

ECL_EXPORT uint64_t GetCycleCount(void)
{
	return g_state.frame_count;
}

/* Memory domains are self-described after Init; this core keeps no
 * inspectable RAM domain (its state is the whole miniBox machine). */
ECL_EXPORT int GetMemoryDomainCount(void)
{
	return 0;
}

ECL_EXPORT const char *GetMemoryDomainName(int index)
{
	(void)index;
	return "";
}

ECL_EXPORT uint8_t *GetMemoryDomainPtr(int index)
{
	(void)index;
	return nullptr;
}

ECL_EXPORT int64_t GetMemoryDomainSize(int index)
{
	(void)index;
	return 0;
}

ECL_EXPORT int GetMemoryDomainWritable(int index)
{
	(void)index;
	return 0;
}

ECL_EXPORT int GetMemoryDomainHidden(int index)
{
	(void)index;
	return 0;
}

ECL_EXPORT int chimera_llvmpipe_avx2(void)
{
	return g_state.drawing_code ? 1 : 0;
}

ECL_EXPORT int chimera_llvmpipe_texture_filter(void)
{
	return g_state.texture_filter;
}

ECL_EXPORT int chimera_llvmpipe_max_anisotropy(void)
{
	return g_state.max_anisotropy;
}

ECL_EXPORT const char *SuggestSettings(void)
{
	static char answer[1024];
	char slot[512] = "";
	chimera_vfs_reset();
	if (chimera_slot_count("game") > 0)
		chimera_slot_name("game", 0, slot, sizeof slot);
	if (!slot[0]) {
		uint8_t *data = nullptr;
		size_t size = 0;
		if (chimera_host_read_file("rom.name", &data, &size)) {
			size_t n = size < sizeof slot - 1 ? size : sizeof slot - 1;
			memcpy(slot, data, n);
			slot[n] = 0;
			free(data);
			while (n && (slot[n - 1] == '\n' || slot[n - 1] == '\r' || slot[n - 1] == ' '))
				slot[--n] = 0;
		}
	}
	if (!slot[0])
		strcpy(slot, "game");
	if (!chimera_vfs_init_game(slot)) {
		snprintf(answer, sizeof answer,
			"{\"values\":{},\"note\":\"No Ren'Py game zip was found in the project.\"}");
		return answer;
	}
	char gen_err[256] = "";
	if (!chimera_vfs_scan_generation(gen_err, sizeof gen_err)) {
		snprintf(answer, sizeof answer,
			"{\"values\":{},\"note\":\"This core runs Ren'Py 8.5 games; the game in the project is refused (its script or archive belongs to another generation of Ren'Py).\"}");
		return answer;
	}
	snprintf(answer, sizeof answer,
		"{\"values\":{},\"note\":\"A Ren'Py 8.5 game was found in the project; its folder is read from the zip.\"}");
	return answer;
}

ECL_EXPORT int32_t GetSaveDataFileCount(void)
{
	return (int32_t)chimera_savedata_count();
}

ECL_EXPORT const char *GetSaveDataFileName(int32_t i)
{
	return chimera_savedata_name((int)i);
}

ECL_EXPORT int64_t GetSaveDataFileSize(int32_t i)
{
	return chimera_savedata_size((int)i);
}

ECL_EXPORT const uint8_t *GetSaveDataFileBuffer(int32_t i)
{
	return chimera_savedata_buffer((int)i);
}

} /* extern "C" */

/* ---- the Python module `chimera` --------------------------------------- */
/* Called by Ren'Py's interaction loop at a safe point after a savestate load:
 * remakes the screen framebuffer for the fresh bridge context and reports that
 * Ren'Py should drop its cached GL objects and redraw the scene. */
static PyObject *py_take_gl_rebuild(PyObject *self, PyObject *args)
{
	(void)self; (void)args;
	if (!g_state_loaded)
		Py_RETURN_FALSE;
	g_state_loaded = 0;
	if (!g_gl_bridge)
		Py_RETURN_FALSE;
	if (!bridge_init_screen())
		Py_RETURN_FALSE;
	Py_RETURN_TRUE;
}

static PyObject *py_frame_yield(PyObject *self, PyObject *args)
{
	(void)self; (void)args;
	chimera_frame_yield();
	Py_RETURN_NONE;
}

static PyObject *py_urandom(PyObject *self, PyObject *args)
{
	(void)self;
	Py_ssize_t n = 0;
	if (!PyArg_ParseTuple(args, "n", &n))
		return nullptr;
	if (n < 0) {
		PyErr_SetString(PyExc_ValueError, "negative length");
		return nullptr;
	}
	PyObject *rv = PyBytes_FromStringAndSize(nullptr, n);
	if (!rv)
		return nullptr;
	if (n)
		chimera_random_bytes((uint8_t *)PyBytes_AS_STRING(rv), (size_t)n);
	return rv;
}

static PyMethodDef chimera_methods[] = {
	{"frame_yield", py_frame_yield, METH_NOARGS, "Park the game thread until the next frame."},
	{"take_gl_rebuild", py_take_gl_rebuild, METH_NOARGS, "True once after a load that needs the bridge screen rebuilt."},
	{"urandom", py_urandom, METH_VARARGS, "Deterministic bytes from the machine's entropy stream."},
	{nullptr, nullptr, 0, nullptr},
};

static struct PyModuleDef chimera_module = {
	PyModuleDef_HEAD_INIT,
	"chimera",
	"The Chimera core's own hooks for Ren'Py.",
	-1,
	chimera_methods,
};

extern "C" PyMODINIT_FUNC PyInit_chimera(void)
{
	return PyModule_Create(&chimera_module);
}
