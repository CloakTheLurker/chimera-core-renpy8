#!/usr/bin/env python3
"""Builds patches/0001-chimera-core.patch from a clean Ren'Py tree into a
working copy. Usage: _mkrenpypatch.py <orig> <work> <out>"""
import os, shutil, subprocess, sys

orig, work, out = sys.argv[1:4]
if os.path.exists(work):
    shutil.rmtree(work)
shutil.copytree(orig, work)

def edit(rel, old, new, count=1):
    path = os.path.join(work, rel)
    text = open(path, encoding="utf-8").read()
    if text.count(old) < count:
        raise SystemExit(f"not found in {rel}: {old[:80]!r}")
    text = text.replace(old, new, count)
    open(path, "w", encoding="utf-8", newline="\n").write(text)

# ---- the frame boundary: park the game's thread between frames ------------
edit("renpy/display/core.py",
"""        if renpy.emscripten:
            emscripten.sleep(0)

            while True:
                ev = pygame.event.poll()
                if ev.type != pygame.NOEVENT:
                    break

                emscripten.sleep(1)

        else:
            ev = pygame.event.wait()
""",
"""        # Chimera: the game runs on its own thread and yields here, between
        # frames, until the core advances the clock and delivers this frame's
        # events. Without an event this parks until the next frame.
        import chimera

        while True:
            chimera.frame_yield()
            ev = pygame.event.poll()
            if ev.type != pygame.NOEVENT:
                break
""")

edit("renpy/display/core.py",
"""                if ev.type == pygame.NOEVENT:
                    if can_block and (not needs_redraw) and (not self.prediction_coroutine) and (not self.mouse_move):
                        pygame.time.wait(1)

                    continue
""",
"""                if ev.type == pygame.NOEVENT:
                    # Chimera: one loop iteration per frame even when an
                    # animation wants a redraw; the clock is the machine's.
                    import chimera

                    chimera.frame_yield()

                    continue
""")

# ---- GPU bridge: after a state load with a new GL context, rebuild --------
edit("renpy/display/core.py",
"""            while rv is None:
                renpy.plog(1, "start of interact while loop")

                renpy.execution.not_infinite_loop(10)""",
"""            while rv is None:
                renpy.plog(1, "start of interact while loop")

                # Chimera: a savestate load gave the GPU bridge a fresh context;
                # rebuild Ren'Py's GL objects from the restored scene.
                import chimera
                if chimera.take_gl_rebuild():
                    self.kill_textures()
                    self.display_reset = True
                    self.force_redraw = True
                    self.restart_interaction = True

                renpy.execution.not_infinite_loop(10)""")

# ---- fixed 44100 Hz stereo, no audio periodic thread ----------------------
edit("renpy/config.py", "sound_sample_rate = 48000", "sound_sample_rate = 44100")
edit("renpy/config.py",
"""# Should the audio periodic callback run in its own thread.
audio_periodic_thread = True
if renpy.emscripten:
    audio_periodic_thread = False
""",
"""# Should the audio periodic callback run in its own thread.
audio_periodic_thread = False
""")

# ---- logs to /dev/null (the console keeps what the game prints) -----------
edit("renpy/log.py",
"""            fn = os.path.join(base, self.name + ".txt")

            altfn = os.path.join(tempfile.gettempdir(), "renpy-" + self.name + ".txt")
""",
"""            fn = "/dev/null"

            altfn = "/dev/null"
""")

# ---- saves, persistent and logs under /user -------------------------------
edit("renpy.py",
"""    if save_directory is None:
        save_directory = renpy.config.save_directory
        save_directory = renpy.exports.fsencode(save_directory) # type: ignore
""",
"""    # Chimera: saves and persistent live in the core's /user memory.
    return "/user"

    if save_directory is None:
        save_directory = renpy.config.save_directory
        save_directory = renpy.exports.fsencode(save_directory) # type: ignore
""")

edit("renpy.py",
"""    if renpy.android:
        return os.environ['ANDROID_PUBLIC']

    return basedir
""",
"""    if renpy.android:
        return os.environ['ANDROID_PUBLIC']

    # Chimera: the log directory exists in the core's memory; the log file
    # itself goes to /dev/null (renpy/log.py).
    return "/user/logs"
""")

edit("renpy/persistent.py",
"""    # Make the new persistent directory, why not?
    try:
        os.makedirs(files[-1])  # type: ignore
    except Exception:
        pass
""",
"""    # Chimera: multi-persistent lives under /user too.
    files = [os.path.join(renpy.config.savedir, "persistent")]

    # Make the new persistent directory, why not?
    try:
        os.makedirs(files[-1])  # type: ignore
    except Exception:
        pass
""")

# ---- the runtime archive is read-only: do not try to write .rpyc into it ---
edit("renpy/script.py",
"""                if not renpy.macapp:
                    try:
                        with open(rpycfn, "wb") as f:
""",
"""                # Chimera: /game is the mounted read-only zip and /renpy and
                # /py a read-only archive; a script without a matching
                # compiled copy is compiled in memory.
                if not renpy.macapp and not rpycfn.startswith(("/game/", "/renpy/", "/py/")):
                    try:
                        with open(rpycfn, "wb") as f:
""")

# ---- no background threads ------------------------------------------------
edit("renpy/display/im.py",
"""        # The preload thread.
        if not renpy.emscripten:
            self.preload_thread = threading.Thread(target=self.preload_thread_main, name="preloader")
            self.preload_thread.daemon = True
            self.preload_thread.start()
        else:
            self.preload_thread = None
""",
"""        # Chimera: no preload thread; images load when they are drawn.
        self.preload_thread = None
""")

edit("renpy/display/im.py",
"""        with self.preload_lock:
            return not self.preloads
""",
"""        # Chimera: without a preload thread there is nothing pending.
        return True
""")

edit("renpy/savelocation.py",
"""    if not renpy.emscripten:
        scan_thread = threading.Thread(target=run_scan_thread)
        scan_thread.start()
""",
"""    # Chimera: no scan thread; init already scanned the locations.
    scan_thread = None
""")

edit("renpy/loadsave.py",
"""    if not renpy.emscripten:
        autosave_thread = threading.Thread(target=autosave_thread_function, args=(take_screenshot,))
        autosave_thread.daemon = True
        autosave_thread.start()
    else:
        autosave_thread_function(take_screenshot)
""",
"""    # Chimera: autosave in the game's thread, at this interaction.
    autosave_thread_function(take_screenshot)
""")

edit("renpy/audio/audio.py",
"""        if not renpy.emscripten:
            periodic_thread = threading.Thread(target=periodic_thread_main)
            periodic_thread.daemon = True
            periodic_thread.start()
        else:
            periodic_thread = None
""",
"""        # Chimera: periodic() runs the pass in the game's thread.
        periodic_thread = None
""")

# ---- shader cache off ------------------------------------------------------
edit("renpy/gl2/gl2shadercache.py",
"""    def save(self):
        \"\"\"
        Saves the list of shaders to the file.
        \"\"\"

        if not self.dirty:
""",
"""    def save(self):
        \"\"\"
        Saves the list of shaders to the file.
        \"\"\"

        # Chimera: the shader cache is off; nothing is written.
        return

        if not self.dirty:
""")

edit("renpy/gl2/gl2shadercache.py",
"""    def load(self):
        \"\"\"
        Loads the list of shaders from the file, and compiles all shaders
        for which the parts exist, and for which compilation can succeed.
        \"\"\"

        try:
""",
"""    def load(self):
        \"\"\"
        Loads the list of shaders from the file, and compiles all shaders
        for which the parts exist, and for which compilation can succeed.
        \"\"\"

        # Chimera: the shader cache is off.
        return

        try:
""")

# ---- no network ------------------------------------------------------------
edit("renpy/exports/fetchexports.py",
"""try:
    import urllib.request

    proxies = urllib.request.getproxies()
except Exception as e:
    proxies = {}
""",
"""# Chimera: no network; fetch fails cleanly without importing urllib.
proxies = {}
""")

edit("renpy/exports/fetchexports.py",
"""    import threading
    import requests

    # Because we don't have nonlocal yet.
    resp = [None]
""",
"""    # Chimera: no network.
    return FetchError("Network is not available in this core.", None)

    import threading
    import requests

    # Because we don't have nonlocal yet.
    resp = [None]
""")

# ---- sound: the core mixes the channels itself, no SDL audio device -------
edit("src/renpysound_core.c",
"""    if (SDL_Init(SDL_INIT_AUDIO)) {
        error(SDL_ERROR);
        return;
    }

    audio_spec.freq = freq;
    audio_spec.format = AUDIO_F32;
    audio_spec.channels = stereo;
    audio_spec.samples = samples;
    audio_spec.callback = callback;
    audio_spec.userdata = NULL;

    if (SDL_OpenAudio(&audio_spec, NULL)) {
        error(SDL_ERROR);
        return;
    }

    media_init(audio_spec.freq, status, equal_mono);

    SDL_PauseAudio(0);

    linear_fades = linear_fades_;
""",
"""    /* Chimera: no SDL audio device and no audio thread. The spec is filled
     * in here, and the core pulls one frame's share of samples with
     * RPS_chimera_mix() at the end of every frame. */
    audio_spec.freq = freq;
    audio_spec.format = AUDIO_F32;
    audio_spec.channels = stereo;
    audio_spec.samples = samples;
    audio_spec.callback = callback;
    audio_spec.userdata = NULL;

    media_init(audio_spec.freq, status, equal_mono);

    linear_fades = linear_fades_;
""")

edit("src/renpysound_core.c",
"""    int i;

    LOCK_AUDIO();
    SDL_PauseAudio(1);
    UNLOCK_AUDIO();

    for (i = 0; i < num_channels; i++) {
        RPS_stop(i);
    }

    SDL_CloseAudio();

    num_channels = 0;
""",
"""    int i;

    for (i = 0; i < num_channels; i++) {
        RPS_stop(i);
    }

    num_channels = 0;
""")

edit("src/renpysound_core.c",
"""void RPS_global_pause(int pause) {
    int i;

    SDL_PauseAudio(pause);

    for (i = 0; i < num_channels; i++) {
""",
"""void RPS_global_pause(int pause) {
    int i;

    for (i = 0; i < num_channels; i++) {
""")

edit("src/renpysound_core.c",
"""void RPS_advance_time(void) {
	media_advance_time();
}
""",
"""void RPS_advance_time(void) {
	media_advance_time();
}

/* Chimera: mix exactly `frames` stereo frames of float samples now. */
void RPS_chimera_mix(float *stream, int frames) {
	callback(NULL, (Uint8 *) stream, frames * 2 * (int) sizeof(float));
}
""")

# ---- no busy loop when an animation asks for a redraw at the fixed clock --
edit("renpy/display/core.py",
"""                        if time_left <= 0:
                            try:
                                pygame.event.post(self.redraw_event)
                            except Exception:
                                pass
                            pygame.time.set_timer(REDRAW, 0)
""",
"""                        if time_left <= 0:
                            # Chimera: the frame boundary yields; posting an
                            # immediate redraw event would spin at a fixed clock.
                            pygame.time.set_timer(REDRAW, 0)
""")

# ---- no immediate timeout event at the exact fixed-clock instant ----------
edit("renpy/display/core.py",
"""                    if time_left <= 0:
                        self.timeout_time = None
                        pygame.time.set_timer(TIMEEVENT, 0)
                        self.post_time_event()
                    elif self.timeout_time != old_timeout_time:
                        # Always set to at least 1ms.
                        pygame.time.set_timer(TIMEEVENT, int(time_left * 1000 + 1))
                        old_timeout_time = self.timeout_time
""",
"""                    if time_left < 0:
                        self.timeout_time = None
                        pygame.time.set_timer(TIMEEVENT, 0)
                        self.post_time_event()
                    elif self.timeout_time != old_timeout_time:
                        # Chimera: a timeout exactly at the current fixed
                        # instant is delivered by the 1ms timer on the next
                        # frame; posting TIMEEVENT now would spin forever.
                        # Always set to at least 1ms.
                        pygame.time.set_timer(TIMEEVENT, int(time_left * 1000 + 1))
                        old_timeout_time = self.timeout_time
""")

# ---- no media decoder thread: decode when the game thread mixes/reads ------
edit("src/ffmedia.c",
"""void media_start(MediaState *ms) {

#ifdef __EMSCRIPTEN__
    decode_sync_start(ms);
#else

    char buf[1024];

\tsnprintf(buf, 1024, "decode: %s", ms->filename);
\tSDL_Thread *t = SDL_CreateThread(decode_thread, buf, (void *) ms);
\tms->thread = t;
#endif
}
""",
"""static void media_decode_init_threadless(MediaState *ms) {
    AVFormatContext *ctx = avformat_alloc_context();
    if (ctx == NULL) {
        ms->ready = 1;
        return;
    }
    ms->ctx = ctx;
    AVIOContext *io_context = rwops_open(ms->rwops);
    if (io_context == NULL) {
        ms->ready = 1;
        return;
    }
    ctx->pb = io_context;
    int err = avformat_open_input(&ctx, ms->filename, NULL, NULL);
    if (err) {
        avformat_free_context(ctx);
        ms->ctx = NULL;
        ms->ready = 1;
        return;
    }
    err = avformat_find_stream_info(ctx, NULL);
    if (err) {
        ms->ready = 1;
        return;
    }
    ms->video_stream = -1;
    ms->audio_stream = -1;
    for (unsigned int i = 0; i < ctx->nb_streams; i++) {
        if (ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (ms->want_video && ms->video_stream == -1)
                ms->video_stream = i;
        }
        if (ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            if (ms->audio_stream == -1)
                ms->audio_stream = i;
        }
    }
    ms->video_context = find_context(ctx, ms->video_stream);
    ms->audio_context = find_context(ctx, ms->audio_stream);
    ms->swr = swr_alloc();
    if (ms->swr == NULL) {
        ms->ready = 1;
        return;
    }
    if (ms->audio_duration < 0) {
#if (LIBAVFORMAT_VERSION_MAJOR < 62)
        if (av_fmt_ctx_get_duration_estimation_method(ctx) != AVFMT_DURATION_FROM_BITRATE) {
#else
        if (ctx->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE) {
#endif
            long long duration = ((long long) ctx->duration) * audio_sample_rate;
            ms->audio_duration = (unsigned int) (duration / AV_TIME_BASE);
            ms->total_duration = 1.0 * ctx->duration / AV_TIME_BASE;
            if (ms->audio_duration < 0 || ms->audio_duration > 3600 * audio_sample_rate)
                ms->audio_duration = -1;
            ms->audio_duration -= (unsigned int) (ms->skip * audio_sample_rate);
        } else {
            ms->audio_duration = -1;
        }
    }
    if (ms->skip != 0.0)
        av_seek_frame(ctx, -1, (int64_t) (ms->skip * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
    ms->ready = 1;
}

void media_start(MediaState *ms) {
    /* Chimera: one thread. Decode in the game thread as frames are mixed and
     * read, so no decoder thread runs beside it and a savestate sees all. */
    media_decode_init_threadless(ms);
    media_read_sync(ms);
}
""")

edit("src/ffmedia.c",
"""int media_video_ready(struct MediaState *ms) {

\tint consumed = 0;
\tint rv = 0;
""",
"""int media_video_ready(struct MediaState *ms) {

\tmedia_read_sync(ms);

\tint consumed = 0;
\tint rv = 0;
""")

edit("src/ffmedia.c",
"""\tdouble offset_time = current_time - ms->time_offset;

\tSDL_LockMutex(ms->lock);

#ifndef __EMSCRIPTEN__
\twhile (!ms->ready) {
\t    SDL_CondWait(ms->cond, ms->lock);
\t}
#endif

\tif (ms->pause_time > 0) {
""",
"""\tdouble offset_time = current_time - ms->time_offset;

\tmedia_read_sync(ms);

\tSDL_LockMutex(ms->lock);

#ifndef __EMSCRIPTEN__
\twhile (!ms->ready) {
\t    SDL_CondWait(ms->cond, ms->lock);
\t}
#endif

\tif (ms->pause_time > 0) {
""")

edit("src/ffmedia.c",
"""int media_read_audio(struct MediaState *ms, Uint8 *stream, int len) {
#ifdef __EMSCRIPTEN__
    media_read_sync(ms);
#endif

\tSDL_LockMutex(ms->lock);
""",
"""int media_read_audio(struct MediaState *ms, Uint8 *stream, int len) {
\tmedia_read_sync(ms);

\tSDL_LockMutex(ms->lock);
""")

# ---- Ren'Py <= 8.4 loader API kept for older 8.x games --------------------
edit("renpy/loader.py",
"""def listdirfiles(common=True, game=True):
""",
"""def cleardirfiles():
    \"\"\"
    Clears the file lists when the game has changed (the Ren'Py 8.0-8.4
    loader API, kept for games that call it).
    \"\"\"

    game_files.clear()
    common_files.clear()


def listdirfiles(common=True, game=True):
""")

subprocess.run(["diff", "-ruN", os.path.basename(orig), os.path.basename(work)],
               cwd=os.path.dirname(os.path.abspath(orig)), check=False,
               stdout=open(out, "w"))
