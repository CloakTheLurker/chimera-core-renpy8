/* chimera_core.h - state and interfaces shared by the core's library files.
 *
 * Everything here is plain memory of the guest machine (static data, heap),
 * so a savestate carries all of it: the clock, the entropy stream, the input
 * levels and their edges, the virtual disk's nodes, and the handshake between
 * the main thread (Chimera's calls) and the game thread (Ren'Py on Python).
 */
#ifndef CHIMERA_CORE_H
#define CHIMERA_CORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHIMERA_MAX_BUTTONS 128
#define CHIMERA_MAX_AXES 8
#define CHIMERA_MAX_AUDIO_FRAMES 4410
#define CHIMERA_MAX_WIDTH 1920
#define CHIMERA_MAX_HEIGHT 1080
#define CHIMERA_AUDIO_RATE 44100

struct ChimeraState {
	/* the fixed clock: frames at fps from the starting second, UTC */
	uint64_t frame_count;
	uint32_t fps;
	int32_t start_time;

	/* splitmix64, in the state */
	uint64_t entropy_state;

	/* the handshake with the game thread */
	volatile uint32_t wake_seq;
	volatile uint32_t parked;
	uint32_t in_frame;
	uint32_t game_started;
	uint32_t game_done;
	uint32_t game_init_done;
	uint64_t audio_mixed_frame;

	/* the picture: its buffer is invisible memory; the readback of every
	 * frame goes there, shown or not */
	uint32_t *picture;
	uint32_t video_w, video_h;
	uint32_t mouse_known;
	int32_t mouse_x, mouse_y;

	/* sound: the last mixed frame's share */
	int16_t audio[CHIMERA_MAX_AUDIO_FRAMES * 2];
	uint32_t audio_frames;

	/* input: the levels Chimera sends, and the levels last delivered */
	uint8_t buttons[CHIMERA_MAX_BUTTONS];
	int32_t axes[CHIMERA_MAX_AXES];
	uint8_t prev_buttons[CHIMERA_MAX_BUTTONS];
	int32_t prev_axes[CHIMERA_MAX_AXES];
	uint8_t caps_lock;

	/* the virtual machine's settings */
	int32_t drawing_code; /* 1 = AVX2, 0 = Baseline */
	int32_t texture_filter; /* 0 = Linear, 1 = Bilinear, 2 = Nearest */
	int32_t max_anisotropy; /* 1 = Off, 16 = On */

	/* the game zip: the host descriptor it is read through, and its size */
	int32_t game_fd;
	int32_t game_fd_valid;
	uint32_t game_entries;
};

extern struct ChimeraState g_state;

/* clock and entropy (chimera_vfs.cpp) */
double chimera_now_seconds(void);
void chimera_now_timespec(int64_t *sec, int32_t *nsec);
void chimera_random_bytes(uint8_t *out, size_t n);

/* the virtual disk (chimera_vfs.cpp) */
void chimera_vfs_reset(void);
int chimera_vfs_init_game(const char *slot_name);
const char *chimera_vfs_load_error(void);
int chimera_vfs_has_game(void);
int chimera_vfs_scan_generation(char *err, size_t errsz);
int chimera_vfs_seed_savedata(void);

/* savedata export (chimera_vfs.cpp) */
int chimera_savedata_count(void);
const char *chimera_savedata_name(int i);
int64_t chimera_savedata_size(int i);
const uint8_t *chimera_savedata_buffer(int i);

/* settings and slots from the mounted control files (chimera_wbx.cpp) */
int chimera_setting_str(const char *key, char *out, int outsz);
long chimera_setting_long(const char *key, long dflt);
int chimera_slot_count(const char *id);
const char *chimera_slot_name(const char *id, int index, char *out, int outsz);
int chimera_host_read_file(const char *name, uint8_t **data, size_t *size);

#ifdef __cplusplus
}
#endif

#endif
