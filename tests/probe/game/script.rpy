# The probe game of the Ren'Py 8.5 core: a tiny screen with a moving picture
# and a looping sound, printing what a game can learn from the machine (the
# clock, the date, random numbers, the keyboard and mouse) every periodic
# tick. Its image and sound live in probe.rpa; script.rpyc is compiled from
# this file by tests/make-test-games.sh.

define config.name = "Chimera probe"
define config.version = "1.0"
define config.screen_width = 1280
define config.screen_height = 720

init -1 python:
    layout.defaults()

init -100 python:
    import os
    import time
    import random
    import pygame

    probe_ticks = 0
    probe_events = []

    _probe_keys = [
        ("A", pygame.K_a), ("B", pygame.K_b), ("C", pygame.K_c),
        ("D", pygame.K_d), ("E", pygame.K_e), ("F", pygame.K_f),
        ("G", pygame.K_g), ("H", pygame.K_h), ("I", pygame.K_i),
        ("J", pygame.K_j), ("K", pygame.K_k), ("L", pygame.K_l),
        ("M", pygame.K_m), ("N", pygame.K_n), ("O", pygame.K_o),
        ("P", pygame.K_p), ("Q", pygame.K_q), ("R", pygame.K_r),
        ("S", pygame.K_s), ("T", pygame.K_t), ("U", pygame.K_u),
        ("V", pygame.K_v), ("W", pygame.K_w), ("X", pygame.K_x),
        ("Y", pygame.K_y), ("Z", pygame.K_z),
        ("Enter", pygame.K_RETURN), ("LeftShift", pygame.K_LSHIFT),
        ("RightShift", pygame.K_RSHIFT), ("LeftCtrl", pygame.K_LCTRL),
        ("LeftAlt", pygame.K_LALT), ("Space", pygame.K_SPACE),
        ("Up", pygame.K_UP), ("Down", pygame.K_DOWN),
        ("Left", pygame.K_LEFT), ("Right", pygame.K_RIGHT),
    ]

    def _probe_tick():
        global probe_ticks
        probe_ticks += 1
        pressed = pygame.key.get_pressed()
        held = ",".join(name for name, key in _probe_keys if pressed[key])
        mx, my = pygame.mouse.get_pos()
        btns = pygame.mouse.get_pressed()
        buttons = ",".join(str(i) for i, on in enumerate(btns) if on)
        saved = ""
        path = os.path.join(renpy.config.savedir, "probe.txt")
        try:
            with open(path, "r") as f:
                saved = f.read().strip()
        except Exception:
            pass
        if probe_ticks == 10:
            with open(path, "w") as f:
                f.write("written at unix %.3f" % time.time())
        game_png = os.path.join(renpy.config.gamedir, "drawings", "probe_written.png")
        if probe_ticks == 10:
            surf = pygame.Surface((8, 8), pygame.SRCALPHA, 32)
            surf.fill((10, 20, 30, 255))
            pygame.image.save(surf, game_png)
        game_wrote = "missing"
        try:
            with open(game_png, "rb") as f:
                if f.read(8) == b"\x89PNG\r\n\x1a\n":
                    game_wrote = "png"
                else:
                    game_wrote = "bad"
        except Exception:
            pass
        game_list = "no"
        if probe_ticks == 11:
            renpy.loader.cleardirfiles()
            if "drawings/probe_written.png" in renpy.list_files():
                game_list = "yes"
        logs = os.path.isdir(renpy.config.logdir)
        draw = renpy.display.draw
        info = getattr(draw, "info", {}) if draw is not None else {}
        renderer = "%s / %s" % (info.get("gpu_name", "?"), info.get("gpu_driver_version", "?"))
        print("probe tick=%d unix=%.6f mono=%.6f rnd=%.6f mouse=%d,%d buttons=%s keys=%s logs=%s saved=[%s] game=[%s] gamelist=[%s] renderer=[%s]" % (
            probe_ticks, time.time(), time.monotonic(), random.random(), mx, my, buttons, held,
            "true" if logs else "false", saved, game_wrote, game_list, renderer))

    config.periodic_callbacks.append(_probe_tick)

transform probe_move:
    xpos 40
    linear 5.0 xpos 520
    linear 5.0 xpos 40
    repeat

screen probe_screen():
    add "probe_bg.png" xpos 0 ypos 0
    add "probe_dot.png" at probe_move yalign 0.5
    text "probe" xalign 0.5 yalign 0.95 color "#ffffff" size 28
    timer 0.016 repeat True action NullAction()

image probe_backdrop = Solid("#102030")

label main_menu:
    return

label start:
    play music "probe.wav"
    scene probe_backdrop
    show screen probe_screen
    $ renpy.pause(600.0, hard=False)
    return
