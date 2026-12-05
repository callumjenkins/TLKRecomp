/* sdl_main.c -- The Lion King playable SDL3 host.
 *
 * usage: tlk_sdl --rom <path.sfc> [options]
 *
 * Runs exactly the emulation path of tlk_headless: same sources, same host
 * contract (headless_host.c), same RtlRunFrame + beam frame driver, same
 * non-extended APU timeline (the framework desktop host turns on
 * RtlEnableExtendedFrameTiming, which bypasses TLK's NTSC SPC ratio; this
 * host never calls it). Everything runs on one thread, so RtlApuLock stays a
 * no-op and the audio device only receives what the main loop queues.
 *
 * Pacing: 60.0988 Hz NTSC (21477272 / 357366) on a wall-clock deadline, or
 * vsync=1 in the ini. Audio: RtlRenderAudio resamples the DSP's 32040 Hz
 * output onto the device rate (with its own ring servo); this host queues
 * rate/60.0988 frames per field, trimmed by up to +/-0.5% to hold the device
 * queue at ~3 fields of latency, so neither side drifts.
 *
 * Options:
 *   --rom path            ROM (required; also rom= in the ini)
 *   --config path         ini file (default tlk_sdl.ini, or $TLK_SDL_INI)
 *   --input tape          per-frame u16 LE $4218 tape (same as tlk_headless)
 *   --input-polled tape   one tape word per game poll (same as tlk_headless)
 *   --input-raw tape      replay a last_session.rec recording (pad word per frame)
 *   --no-record           do not write last_session.rec (live play records by default;
 *                         --frames runs never record unless --record is given)
 *   --record path         record to path instead (also with --input, to test replay)
 *   --lle                 SNESRECOMP_LLE_BOUNCE=0 (same as tlk_headless)
 *   --interp-targets f    SNESRECOMP_LLE_INTERP_TARGET_FILE
 *   --frames N            quit after N frames, print final hashes
 *   --hash-at a,b,...     print frame_sha256 after those frames
 *   --dump-png path       write the last frame as PNG
 *   --no-pace             run as fast as possible (proof runs)
 *   --no-audio            do not open an audio device
 *   --wav path [--wav-seconds S]  record the queued audio (default 10 s)
 *   --scale N  --fullscreen
 *   --save-at N state     write a savestate after frame N (proof runs)
 *   --load state          start from a savestate (frame count continues)
 *   --load-at N state     load a savestate after frame N, in process (proof runs)
 *   --autosave state      autosave to state (scripted runs too; see autosave_seconds in the ini)
 *   --build-id            print the build id that savestate sidecars name, then the git version, exit
 *   --device NAME         the machine name savestate sidecars record, which save sync shows beside a save
 *   --menu-at N           open the settings menu after frame N (screenshots)
 *   --menu-page saves|controls|level|about  with --menu-at: open the Save states, Controls (remap) or Level select
 *                         section, or the About window
 *   --speedrun off|practice  practice mode on or off (overrides the ini)
 *   --practice-level N    level select N (0-13) after frame 1 (proof runs)
 *   --invul N             with --practice-level: debug-menu INVUL 0 off, 1 health, 2 lives
 *   --dump-window path    write the last presented window as PNG (with OpenGL: the
 *                         whole window at its size, shader and menu included)
 *   --rewind-at F:K,...   after frame F, rewind K entries (proof runs)
 *   --rewind-view F:K     after frame F, open the filmstrip K entries back (screenshots)
 *   --selftest-remap      drive the menu/remap/hotplug code with synthetic SDL
 *                         events and a virtual gamepad, print PASS/FAIL, exit
 *   --list-drivers        print the SDL version and the video/audio drivers
 *                         compiled into this binary, exit
 *
 * Without --rom (or rom= in the ini), the .sfc/.smc files next to the binary
 * and in the current directory are verified and the first match is used. If
 * none matches (or the ini's rom is gone), an interactive run asks with the
 * system file dialog and saves the choice as rom= in the ini.
 *
 * Keys (default): arrows, Z=B X=A A=Y S=X Q=L W=R Enter=Start RShift=Select,
 * F11 or Alt+Enter fullscreen. F1-F4 save state slot 1-4, F5-F8 (or
 * Shift+F1-F4) load it; slots are tlk_slotN.state next to the ini. Hold ` (pad:
 * right stick click) for turbo: turbo_speed times faster, 4 by default, sound
 * muted; rebindable on the Controls page. Practice mode (menu, speedrun =
 * practice) adds a level timer, lag counter, input display and best times; F9
 * restarts the level. Backspace opens the rewind filmstrip (also Save states >
 * Rewind): Left/Right step 0.1 s, Up/Down 1 s, Enter plays on from there. Tab or Esc
 * opens the settings menu (emulation pauses): arrows move and change values,
 * Enter selects, Esc or Backspace goes back and closes, Tab closes; System >
 * Quit (pressed twice) quits. Every change applies at once and is saved to the
 * ini. Gamepads default to by position (south=B, east=A, west=Y, north=X);
 * Guide or Back+Start opens the menu. The Controls section rebinds a key or a
 * gamepad button per SNES button (whichever is pressed next), with Reset
 * defaults; bindings go to the ini (b = Z ..., pad_b = a ...). Pads are
 * hotplugged.
 *
 * The menu is recomp-ui's runtime menu (recomp-ui/, MIT): this file gives it
 * rows and callbacks, tlk_menu_imgui.cpp draws it with Dear ImGui over the
 * OpenGL presenter (fonts from assets/fonts next to the binary). Without
 * OpenGL it draws its compact form into the 256x224 picture.
 *
 * Video goes through snesrecomp's OpenGL 3.3 presenter (desktop/opengl.c):
 * the menu's Shader row cycles the bundled presets in assets/shaders next
 * to the binary; Aspect, Smooth and Int. scale apply with or without one.
 * HD Mode 7 (Graphics) binds snesrecomp's 2-4x Mode 7 surface and shows it in
 * place of the native picture, on either presenter.
 * Without OpenGL 3.3 (or with opengl = 0) the plain SDL renderer is used and
 * shaders are unavailable. None of this touches s_pixels, which the hashes,
 * --dump-png and the gates read. */
#include "tlk_game.h"
#include "verified_rom.h"
#include "tlk_font8x8.h"
#include "tlk_savestate.h"
#include "tlk_rewind.h"
#include "tlk_saveinfo.h"
#include "tlk_build_id.h"
#include "tlk_wide.h"

#include "common_cpu_infra.h"
#include "common_rtl.h"
#include "cpu_state.h"
#include "sha256.h"
#include "snes/interp_bridge.h"
#include "snes/joypad.h"
#include "snes/ppu.h"
#include "snes/snes.h"

#define SDL_MAIN_HANDLED 1
#include <SDL3/SDL.h>

#include "display_aspect.h"
#include "util.h"
#ifndef __ANDROID__
/* snesrecomp's desktop OpenGL presenter (GLSL shader presets, aspect). Android draws through SDL_Renderer. */
#include "opengl.h"
#include "gl_core_3_1.h"
void snesrecomp_opengl_set_overlay(void (*draw)(int, int));   /* cmake/runtime-patches/opengl.hunks */
void OpenGLRenderer_Create(struct RendererFuncs *funcs);
#endif
void TlkVideoConfig(const char *shader, int aspect, int smooth);   /* tlk_video.c */
void TlkAssetPath(const char *rel, char *out, size_t n);           /* tlk_assets.c */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#define TruncateFile(f, n) _chsize(_fileno(f), (long)(n))
#else
#include <unistd.h>
#define TruncateFile(f, n) ftruncate(fileno(f), (off_t)(n))
#endif
#include "tlk_compat.h"
#include "tlk_menu_imgui.h"
#include "tlk_touch.h"
#include "tlk_gpu_shader.h"
#include "tlk_scanlines.h"

enum { kWidth = 256, kHeight = 224, kBpp = 4 };
static uint8_t s_pixels[kWidth * kHeight * kBpp];
/* What is shown: the PPU frame plus the menu/toast overlay. Hashes and PNG
 * dumps read s_pixels, never this. */
static uint32_t s_screen[kWidth * kHeight];

#define NTSC_FPS (21477272.0 / 357366.0) /* 60.0988 */

/* ── PNG writer (stored deflate), same as headless_main.c ───────────────── */
static uint32_t s_crc_table[256];
static void CrcInit(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        s_crc_table[n] = c;
    }
}
static uint32_t CrcUpdate(uint32_t c, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) c = s_crc_table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}
static void Be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static int WriteChunk(FILE *f, const char *type, const uint8_t *data, uint32_t len) {
    uint8_t hdr[8], tail[4];
    Be32(hdr, len); memcpy(hdr + 4, type, 4);
    uint32_t crc = CrcUpdate(0xffffffffu, hdr + 4, 4);
    crc = CrcUpdate(crc, data, len) ^ 0xffffffffu;
    Be32(tail, crc);
    return fwrite(hdr, 1, 8, f) == 8 && (len == 0 || fwrite(data, 1, len, f) == len) &&
           fwrite(tail, 1, 4, f) == 4;
}
static int WritePng(const char *path, const uint8_t *px, int w, int h, int pitch) {
    const size_t row = (size_t)w * 3 + 1, raw_len = row * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw) return 0;
    for (int y = 0; y < h; y++) {
        uint8_t *d = raw + row * (size_t)y;
        const uint8_t *s = px + (size_t)pitch * (size_t)y;
        *d++ = 0;
        for (int x = 0; x < w; x++) { d[0] = s[x * 4 + 2]; d[1] = s[x * 4 + 1]; d[2] = s[x * 4 + 0]; d += 3; }
    }
    const size_t nblocks = (raw_len + 65534) / 65535, z_len = 2 + raw_len + nblocks * 5 + 4;
    uint8_t *z = (uint8_t *)malloc(z_len);
    if (!z) { free(raw); return 0; }
    size_t o = 0;
    z[o++] = 0x78; z[o++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_len; i++) { a = (a + raw[i]) % 65521u; b = (b + a) % 65521u; }
    for (size_t off = 0; off < raw_len; off += 65535) {
        size_t n = raw_len - off < 65535 ? raw_len - off : 65535;
        z[o++] = (uint8_t)(off + n == raw_len);
        z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8); z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, raw + off, n); o += n;
    }
    Be32(z + o, (b << 16) | a); o += 4;
    free(raw);
    FILE *f = fopen(path, "wb");
    if (!f) { free(z); return 0; }
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    uint8_t ihdr[13];
    Be32(ihdr, (uint32_t)w); Be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    int ok = fwrite(sig, 1, 8, f) == 8 && WriteChunk(f, "IHDR", ihdr, 13) &&
             WriteChunk(f, "IDAT", z, (uint32_t)o) && WriteChunk(f, "IEND", NULL, 0);
    free(z);
    if (fclose(f) != 0) ok = 0;
    return ok;
}

/* ── Input tape (same semantics as tlk_headless) ────────────────────────── */
static uint16_t *s_tape;
static size_t s_tape_frames;
static int s_polled;
static int s_raw_tape;  /* --input-raw: words are the host pad value, not $4218 */
static size_t s_poll_idx;

static int LoadTape(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0 || len % 2 != 0) { fclose(f); return 0; }
    s_tape_frames = (size_t)len / 2;
    s_tape = (uint16_t *)calloc(s_tape_frames ? s_tape_frames : 1, 2);
    uint8_t *bytes = (uint8_t *)malloc((size_t)len ? (size_t)len : 1);
    int ok = s_tape && bytes && fread(bytes, 1, (size_t)len, f) == (size_t)len;
    fclose(f);
    if (ok)
        for (size_t i = 0; i < s_tape_frames; i++)
            s_tape[i] = (uint16_t)(bytes[2 * i] | (bytes[2 * i + 1] << 8));
    free(bytes);
    return ok;
}
static uint32_t TapeFrame(long frame) {
    if (!s_tape || frame < 0 || (size_t)frame >= s_tape_frames) return 0;
    return s_raw_tape ? s_tape[frame] : joypad_auto_read_word(s_tape[frame]) & 0x0fffu;
}
/* Live sessions record the pad word fed to each emulated frame (u16 LE, from
 * power-on) so a bug seen while playing can be replayed with --input-raw. */
static FILE *s_rec;
static long s_rec_from;   /* the frame its first word is for */
static void RecStop(const char *why) {
    if (!s_rec) return;
    fclose(s_rec); s_rec = NULL;
    fprintf(stderr, "input recording stopped: %s\n", why);
}
/* After a rewind to `frame`: drop the words for the frames that no longer happened. */
static void RecCut(long frame) {
    if (!s_rec) return;
    long at = (frame - s_rec_from) * 2;
    if (fflush(s_rec) != 0 || at < 0 || TruncateFile(s_rec, at) != 0 || fseek(s_rec, at, SEEK_SET) != 0)
        RecStop("cannot cut it back to the rewound frame");
}
static uint16_t TapePolled(void) {
    if (!s_tape || s_poll_idx >= s_tape_frames) return 0;
    return joypad_auto_read_word(s_tape[s_poll_idx]) & 0x0fffu;
}
/* Game pad reads this frame; a frame with none is a lag frame (same rule as
 * tlk_headless --ram-log). */
static unsigned long s_polls_frame;
static void PollHook(CpuState *cpu, uint32_t pc24) {
    (void)cpu; (void)pc24;
    s_polls_frame++;
    if (!s_polled) return;   /* practice mode only counts reads */
    uint16_t w = TapePolled();
    g_snes->input1_currentState = w;
    joypad_set_pad(0, w);
    if (s_poll_idx < s_tape_frames) s_poll_idx++;
}
/* Task CC: the same poll when the pad read runs compiled (cpu_state.hunks aot-pad-read-hook). */
extern void (*g_tlk_aot_pad_read_hook)(void);
static void PollHookCompiled(void) { PollHook(&g_cpu, 0xC0A07C); }

/* ── Config ─────────────────────────────────────────────────────────────── */
/* Runtime pad bits: 0 B, 1 Y, 2 Select, 3 Start, 4 Up, 5 Down, 6 Left,
 * 7 Right, 8 A, 9 X, 10 L, 11 R. Binding 12 is turbo (hold to fast-forward),
 * not a pad bit. */
enum { kSnesButtons = 12, kTurbo = 12, kBindings = 13 };
static const char *const kButtonNames[kBindings] = {
    "b", "y", "select", "start", "up", "down", "left", "right", "a", "x", "l", "r", "turbo" };
static const SDL_Keycode kDefaultKeys[kBindings] = {
    SDLK_Z, SDLK_A, SDLK_RSHIFT, SDLK_RETURN, SDLK_UP, SDLK_DOWN, SDLK_LEFT, SDLK_RIGHT,
    SDLK_X, SDLK_S, SDLK_Q, SDLK_W, SDLK_GRAVE };
/* Gamepad defaults are by position (south=B, east=A, west=Y, north=X). The
 * left stick and the analog triggers always add d-pad / L / R on top. */
static const SDL_GamepadButton kDefaultPad[kBindings] = {
    SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_BACK,
    SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN,
    SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_EAST,
    SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
    SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_STICK };
static SDL_Keycode s_keys[kBindings];
static SDL_GamepadButton s_pad_btn[kBindings];
static void ResetBindings(void) {
    memcpy(s_keys, kDefaultKeys, sizeof s_keys);
    memcpy(s_pad_btn, kDefaultPad, sizeof s_pad_btn);
}
static int s_scale = 3, s_fullscreen, s_vsync, s_audio = 1, s_audio_rate = 48000, s_volume = 100;
/* Turbo: while its key or button is held, run s_turbo_speed frames per shown frame. */
static int s_turbo_speed = 4, s_turbo_held;
/* Video: aspect is a SnesDisplayAspect (default 8:7 = square pixels, the
 * picture as it always was here); shader "" = none, else a .glslp/.glsl path.
 * Shaders need OpenGL 3.3 (opengl = 0 forces the plain SDL renderer). */
static int s_aspect = kSnesDisplayAspect_SquarePixels8x7, s_smooth, s_integer, s_opengl = 1;
static char s_shader[1024];
/* shader_param lines: a preset's #pragma parameter set from the ini. They are kept when the preset changes, and a
 * preset without that parameter ignores it. */
enum { kMaxShaderParams = 32 };
static struct { char name[48]; float value; } s_shader_params[kMaxShaderParams];
static int s_shader_param_count;
static const char *const kShaders[][2] = {
    { "", "off" },
    { "assets/shaders/crt-soft.glslp", "CRT" },
    { "assets/shaders/lcd-grid.glslp", "LCD grid" },
    { "assets/shaders/sharp.glslp", "Sharpen" },
    { "assets/shaders/warm-composite.glslp", "Composite" },
    { "assets/shaders/pvm.glslp", "PVM" } };
enum { kShaderCount = sizeof kShaders / sizeof kShaders[0] };
/* HD Mode 7 (snesrecomp's PpuBindMode7HdSurface): 0 = off, else 2..4. The PPU
 * also draws each line into s_hd at that scale, resampling Mode 7 lines at the
 * finer grid and copying every other line pixel for pixel. Only what is shown
 * changes: s_pixels, the hashes and --dump-png stay native. */
static int s_hd_mode7;
static uint32_t *s_hd;
/* Scanlines over the SDL renderer's picture: how dark the gap between two of
 * the game's lines is, in percent; 0 is off. */
static int s_scanlines;
static const char *const kHdMode7Choices[] = { "off", "2x", "3x", "4x" };
/* Widescreen (tlk_wide.c): 0 off, 1 16:9, 2 21:9, 3 the window's shape. Levels
 * are drawn wider by a host compositor; other screens stay 4:3 with black
 * sides. s_wide_hud puts the HUD at the picture's edges. Hashes and
 * --dump-png stay native. */
#ifdef __ANDROID__
static int s_wide = 3, s_wide_hud = 1;   /* widens only a screen wider than the picture */
#else
static int s_wide, s_wide_hud = 1;
#endif
/* Widescreen enemies: 1 widens the game's spawn window by the margin, so
 * enemies are created out of view (tlk_wide.c TlkWideSetSpawnLead). This
 * changes the game: recordings and tapes made without it do not replay. */
static int s_wide_spawn, s_wide_extra;
static const char *const kWideSpawnChoices[] = { "as the game", "out of view" };
static const char *const kWideChoices[] = { "off", "16:9", "21:9", "fit window" };
static const char *const kWideIni[] = { "off", "16:9", "21:9", "adaptive" };
static const char *const kWideHudChoices[] = { "in place", "at the edges" };
static uint32_t s_wide_px[TLK_WIDE_MAX_WIDTH * TLK_WIDE_HEIGHT];
static double s_wide_aspect;   /* aspect of the picture being shown, 0 when native */
static const char *const kTouchChoices[] = { "auto", "on", "off" };
static int s_touch_mode, s_touch_size = 100, s_touch_opacity = 40, s_touch_haptics = 1;
/* autosave_seconds: seconds of play between autosaves; 0 turns the autosave off. */
#ifdef __ANDROID__
static int s_autosave_seconds = 60;
#else
static int s_autosave_seconds;
#endif
enum { kRewindEvery = 6 };
static int s_rewind_seconds = 60;
static int s_practice;   /* speedrun = practice: level timer, lag, inputs, best times, restart */
/* How the open menu covers the game, in percent: dimming of the picture
 * behind it, and how solid its panel is (see recomp_runtime_ui_set_backdrop). */
static int s_menu_dim = RECOMP_RUNTIME_UI_DEFAULT_DIM_PERCENT, s_menu_opacity = 100;
static char s_rom_cfg[1024];
static const char *s_cfg_path;

static char *Trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* Plain "key = value" lines; [sections] and ; or # comments are ignored.
 * Keys: rom, scale, fullscreen, vsync, audio, audio_rate, volume, shader,
 * shader_param (NAME VALUE, one line each), aspect (4:3 8:7 1:1), smooth,
 * integer_scale, opengl, hd_mode7 (0 or 2-4),
 * widescreen (off 16:9 21:9 adaptive), widescreen_hud (edges or in place),
 * widescreen_enemies (as the game or out of view), turbo_speed (2-16),
 * scanlines (0-100), speedrun (off or practice), menu_dim and menu_opacity
 * (0-100), autosave_seconds (0 off), rewind_seconds (0 off, up to 300), and one per binding
 * (b y select start up down left right a x l r turbo) holding an SDL key name such
 * as "Z", "Return", "Right Shift", "Up". */
static void LoadConfig(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = Trim(line);
        if (!*s || *s == ';' || *s == '#' || *s == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = Trim(s), *v = Trim(eq + 1);
        for (char *p = k; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (!strcmp(k, "rom")) snprintf(s_rom_cfg, sizeof s_rom_cfg, "%s", v);
        else if (!strcmp(k, "scale")) s_scale = atoi(v);
        else if (!strcmp(k, "fullscreen")) s_fullscreen = atoi(v);
        else if (!strcmp(k, "vsync")) s_vsync = atoi(v);
        else if (!strcmp(k, "audio")) s_audio = atoi(v);
        else if (!strcmp(k, "audio_rate")) s_audio_rate = atoi(v);
        else if (!strcmp(k, "volume")) s_volume = atoi(v);
        else if (!strcmp(k, "shader")) snprintf(s_shader, sizeof s_shader, "%s", v);
        else if (!strcmp(k, "shader_param")) {
            char name[48];
            float value;
            int i = 0;
            if (sscanf(v, "%47s %f", name, &value) != 2) { fprintf(stderr, "config: shader_param wants NAME VALUE\n"); continue; }
            while (i < s_shader_param_count && strcmp(s_shader_params[i].name, name)) i++;
            if (i == kMaxShaderParams) { fprintf(stderr, "config: more than %d shader_param names; %s is ignored\n", kMaxShaderParams, name); continue; }
            if (i == s_shader_param_count) s_shader_param_count++;
            snprintf(s_shader_params[i].name, sizeof s_shader_params[i].name, "%s", name);
            s_shader_params[i].value = value;
        }
        else if (!strcmp(k, "aspect")) {
            uint8_t a;
            if (SnesDisplayAspect_Parse(v, &a)) s_aspect = a;
            else fprintf(stderr, "config: unknown aspect '%s' (4:3, 8:7 or 1:1)\n", v);
        }
        else if (!strcmp(k, "smooth")) s_smooth = atoi(v);
        else if (!strcmp(k, "integer_scale")) s_integer = atoi(v);
        else if (!strcmp(k, "opengl")) s_opengl = atoi(v);
        else if (!strcmp(k, "scanlines")) s_scanlines = SDL_clamp(atoi(v), 0, 100);
        else if (!strcmp(k, "hd_mode7")) s_hd_mode7 = atoi(v) >= 2 ? SDL_min(atoi(v), 4) : 0;
        else if (!strcmp(k, "widescreen")) {
            s_wide = 0;
            for (int i = 1; i < 4; i++) if (!strcmp(v, kWideIni[i])) s_wide = i;
            if (!s_wide && strcmp(v, "off")) fprintf(stderr, "config: unknown widescreen '%s' (off, 16:9, 21:9, adaptive)\n", v);
        }
        else if (!strcmp(k, "widescreen_hud")) s_wide_hud = strcmp(v, "in place") != 0;
        else if (!strcmp(k, "widescreen_enemies")) s_wide_spawn = !strcmp(v, "out of view");
        else if (!strcmp(k, "turbo_speed")) s_turbo_speed = SDL_clamp(atoi(v), 2, 16);
        else if (!strcmp(k, "speedrun")) s_practice = !strcmp(v, "practice");
        else if (!strcmp(k, "menu_dim")) s_menu_dim = SDL_clamp(atoi(v), 0, 100);
        else if (!strcmp(k, "menu_opacity")) s_menu_opacity = SDL_clamp(atoi(v), 0, 100);
        else if (!strcmp(k, "touch")) {
            s_touch_mode = 0;
            for (int i = 1; i < 3; i++) if (!strcmp(v, kTouchChoices[i])) s_touch_mode = i;
        }
        else if (!strcmp(k, "touch_size")) s_touch_size = SDL_clamp(atoi(v), 50, 150);
        else if (!strcmp(k, "touch_opacity")) s_touch_opacity = SDL_clamp(atoi(v), 10, 100);
        else if (!strcmp(k, "touch_haptics")) s_touch_haptics = atoi(v) != 0;
        else if (!strcmp(k, "autosave_seconds")) s_autosave_seconds = SDL_max(atoi(v), 0);
        else if (!strcmp(k, "rewind_seconds")) s_rewind_seconds = SDL_clamp(atoi(v), 0, 300);
        else if (!strncmp(k, "pad_", 4)) {
            for (int i = 0; i < kBindings; i++)
                if (!strcmp(k + 4, kButtonNames[i])) {
                    SDL_GamepadButton b = SDL_GetGamepadButtonFromString(v);
                    if (b != SDL_GAMEPAD_BUTTON_INVALID) s_pad_btn[i] = b;
                    else fprintf(stderr, "config: unknown gamepad button '%s' for %s\n", v, k);
                }
        } else {
            for (int i = 0; i < kBindings; i++)
                if (!strcmp(k, kButtonNames[i])) {
                    SDL_Keycode kc = SDL_GetKeyFromName(v);
                    if (kc != SDLK_UNKNOWN) s_keys[i] = kc;
                    else fprintf(stderr, "config: unknown key name '%s' for %s\n", v, k);
                }
        }
    }
    fclose(f);
}

/* Rewrites the ini with the current settings (comments are not kept). */
static int SaveConfig(void) {
    FILE *f = fopen(s_cfg_path, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", s_cfg_path); return 0; }
    fprintf(f, "; tlk_sdl settings (rewritten by the in-game settings menu)\n");
    if (s_rom_cfg[0]) fprintf(f, "rom = %s\n", s_rom_cfg);
    fprintf(f, "scale = %d\nfullscreen = %d\nvsync = %d\naudio = %d\naudio_rate = %d\nvolume = %d\n",
            s_scale, s_fullscreen, s_vsync, s_audio, s_audio_rate, s_volume);
    fprintf(f, "; shader: empty, a bundled assets/shaders/*.glslp, or with OpenGL your own .glslp/.glsl path\n");
    fprintf(f, "shader = %s\n", s_shader);
    fprintf(f, "; shader_param = NAME VALUE sets one of a preset's parameters, such as BEAM_MAX for pvm\n");
    for (int i = 0; i < s_shader_param_count; i++)
        fprintf(f, "shader_param = %s %g\n", s_shader_params[i].name, s_shader_params[i].value);
    fprintf(f, "aspect = %s\nsmooth = %d\ninteger_scale = %d\nopengl = %d\n",
            SnesDisplayAspect_Name(s_aspect), s_smooth, s_integer, s_opengl);
    fprintf(f, "; scanlines without OpenGL: how dark the gap between lines is, percent (0 = off)\nscanlines = %d\n",
            s_scanlines);
    fprintf(f, "; Mode 7 drawn at 2-4x the native resolution (0 = off), except under a shader\nhd_mode7 = %d\n", s_hd_mode7);
    fprintf(f, "; levels drawn wider: off, 16:9, 21:9 or adaptive (the window's shape)\nwidescreen = %s\n"
               "; HUD in widescreen: edges or in place\nwidescreen_hud = %s\n",
            kWideIni[s_wide], s_wide_hud ? "edges" : "in place");
    fprintf(f, "; widescreen enemies: \"as the game\" or \"out of view\" (created beyond the wider picture;\n"
               "; changes the game, so recordings and tapes made without it do not replay)\nwidescreen_enemies = %s\n",
            kWideSpawnChoices[s_wide_spawn]);
    fprintf(f, "; hold turbo to run turbo_speed times faster\nturbo_speed = %d\n", s_turbo_speed);
    fprintf(f, "speedrun = %s\n", s_practice ? "practice" : "off");
    fprintf(f, "; settings menu: game dimming and panel opacity, percent\nmenu_dim = %d\nmenu_opacity = %d\n",
            s_menu_dim, s_menu_opacity);
    fprintf(f, "; touchscreen pad: auto, on or off; its size and opacity, percent; on a phone, a vibration on each press (1 on, 0 off)\n"
               "touch = %s\ntouch_size = %d\ntouch_opacity = %d\ntouch_haptics = %d\n",
            kTouchChoices[s_touch_mode], s_touch_size, s_touch_opacity, s_touch_haptics);
    fprintf(f, "; tlk_autosave.state: every N seconds of play, and on leaving the app or quitting (0 = off)\n"
               "autosave_seconds = %d\n", s_autosave_seconds);
    fprintf(f, "; rewind: seconds of play kept to go back to (0 = off, at most 300)\nrewind_seconds = %d\n", s_rewind_seconds);
    fprintf(f, "; keys use SDL key names\n");
    for (int i = 0; i < kBindings; i++) fprintf(f, "%s = %s\n", kButtonNames[i], SDL_GetKeyName(s_keys[i]));
    fprintf(f, "; gamepad buttons use SDL names (a = south, b = east, x = west, y = north,\n"
               "; back, start, guide, leftshoulder, rightshoulder, dpup, dpdown, ...)\n");
    for (int i = 0; i < kBindings; i++)
        fprintf(f, "pad_%s = %s\n", kButtonNames[i], SDL_GetGamepadStringForButton(s_pad_btn[i]));
    return fclose(f) == 0;
}

/* Last directory separator in a path ('\\' too on Windows), or NULL. */
static const char *LastSep(const char *p) {
    const char *sl = strrchr(p, '/');
#ifdef _WIN32
    const char *bs = strrchr(p, '\\');
    if (bs && (!sl || bs > sl)) sl = bs;
#endif
    return sl;
}

/* A file next to the ini. */
static void SidePath(const char *name, char *out, size_t n) {
    const char *sl = LastSep(s_cfg_path);
    if (sl) snprintf(out, n, "%.*s/%s", (int)(sl - s_cfg_path), s_cfg_path, name);
    else snprintf(out, n, "%s", name);
}

/* Savestate slot path: tlk_slotN.state in the ini's directory. */
static void SlotPath(int slot, char *out, size_t n) {
    char name[32];
    snprintf(name, sizeof name, "tlk_slot%d.state", slot);
    SidePath(name, out, n);
}

/* ── Overlay: 8x8 text in the 256x224 logical space ────────────────────── */
static char s_toast[64];
static uint64_t s_toast_until;

static void Toast(const char *msg) {
    snprintf(s_toast, sizeof s_toast, "%s", msg);
    s_toast_until = SDL_GetTicksNS() + 2000000000ull;
    fprintf(stderr, "%s\n", msg);
}

/* The overlay is drawn in software into s_screen, so a shader treats it like
 * the game picture and both presenters show the same thing. */
static uint32_t s_ink;
static void Ink(int r, int g, int b) { s_ink = (uint32_t)(r << 16 | g << 8 | b); }

static void DrawText(int x, int y, const char *t) {
    for (; *t; t++, x += 8) {
        int c = (unsigned char)*t;
        if (c < 32 || c > 126) c = '?';
        for (int r = 0; r < 8; r++) {
            uint8_t bits = kTlkFont8x8[c - 32][r];
            for (int b = 0; b < 8; b++)
                if ((bits & (1u << b)) && x + b >= 0 && x + b < kWidth && y + r >= 0 && y + r < kHeight)
                    s_screen[(y + r) * kWidth + x + b] = s_ink;
        }
    }
}

/* Black at alpha 230/255 over the picture. */
static void Panel(int x, int y, int w, int h) {
    for (int j = y; j < y + h && j < kHeight; j++)
        for (int i = x; i < x + w && i < kWidth; i++) {
            uint32_t p = s_screen[j * kWidth + i];
            uint32_t r = (p >> 16 & 255) * 25 / 255, g = (p >> 8 & 255) * 25 / 255, b = (p & 255) * 25 / 255;
            s_screen[j * kWidth + i] = r << 16 | g << 8 | b;
        }
}

/* Host state shared by main() and the event handler. */
static SDL_Window *win;
static SDL_Renderer *ren;      /* plain SDL presenter, when OpenGL is off or unavailable */
static SDL_Texture *tex;
static SDL_Texture *s_scan_tex;   /* one column of scanlines, s_scan_h tall at s_scan_pct */
static int s_scan_h, s_scan_pct;
#ifndef __ANDROID__
static struct RendererFuncs s_gl;
#endif
static int s_gl_on;            /* the OpenGL presenter owns the window */
static int s_gpu_shaders;      /* the SDL renderer is SDL's GPU renderer, with the presets compiled in */
#ifndef __ANDROID__
int snesrecomp_opengl_set_param(const char *name, float value);   /* cmake/runtime-patches/opengl.hunks */
#endif
static SDL_AudioStream *astream;
static int pace = 1, running = 1;
static long frame;
static const char *input_path;
static double audio_acc;

/* Level select names, debug-menu order. */
static const char *const kSelectNames[14] = {
    "Pridelands", "Monkeys", "Graveyard", "Stampede", "Exile", "Hakuna", "Destiny",
    "Be Prepared", "Return", "Pride Rock", "Bug Toss", "Bug Hunt 1", "Bug Hunt 2", "Bug Hunt 3" };
/* Debug-menu INVUL ($7FFF9C): 1 refills health every frame ($C00201), 2 resets
 * lives to 3 before each death ($C08AD9). */
static const char *const kInvulNames[3] = { "Off", "Infinite health", "Infinite lives" };
static int s_sel_level, s_sel_invul;
/* Menu state the rest of the host reads. The menu itself (rows, cursor,
 * drawing) is recomp-ui's runtime menu, built by MenuCreate. s_menu_imgui: it
 * is drawn with Dear ImGui over the whole window, else into s_screen. */
static RecompRuntimeUi *s_ui;
static int s_menu_open, s_menu_imgui, s_key_sel, s_key_wait;
static int s_about;   /* the About window is over the menu; any back/accept closes it */

/* Short on-screen names by position; the ini keeps SDL's names. */
static const char *PadName(SDL_GamepadButton b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return "Bottom";
    case SDL_GAMEPAD_BUTTON_EAST: return "Right";
    case SDL_GAMEPAD_BUTTON_WEST: return "Left";
    case SDL_GAMEPAD_BUTTON_NORTH: return "Top";
    case SDL_GAMEPAD_BUTTON_BACK: return "Back";
    case SDL_GAMEPAD_BUTTON_GUIDE: return "Guide";
    case SDL_GAMEPAD_BUTTON_START: return "Start";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "L3";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "R3";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "LB";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "RB";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-Up";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-Down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-Left";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-Right";
    default: {
        const char *s = SDL_GetGamepadStringForButton(b);
        return s ? s : "-";
    }
    }
}

/* Index of s_shader in kShaders, or -1 for a custom path from the ini. */
static int ShaderIndex(void) {
    for (int i = 0; i < kShaderCount; i++)
        if (!strcmp(s_shader, kShaders[i][0])) return i;
    return -1;
}

static void DrawToast(void) {
    if (!s_toast[0] || SDL_GetTicksNS() > s_toast_until) return;
    int w = (int)strlen(s_toast) * 8 + 8, y = s_practice && !s_menu_open ? 24 : 4;   /* practice: under its timer */
    Panel(4, y, w, 16);
    Ink(255, 255, 255);
    DrawText(8, y + 4, s_toast);
}

/* ── No ROM: the prompt in the game window ─────────────────────────────── */
static int s_rom_prompt;            /* Present() shows the ROM prompt instead of the game */
static const char *s_rom_note[2];   /* up to two lines under it (wrong file, no dialog) */

static void DrawTextScaled(int x, int y, const char *t, int s) {
    for (; *t; t++, x += 8 * s) {
        int c = (unsigned char)*t;
        if (c < 32 || c > 126) c = '?';
        for (int r = 0; r < 8 * s; r++)
            for (int b = 0; b < 8 * s; b++)
                if ((kTlkFont8x8[c - 32][r / s] & (1u << (b / s))) && x + b >= 0 && x + b < kWidth &&
                    y + r >= 0 && y + r < kHeight)
                    s_screen[(y + r) * kWidth + x + b] = s_ink;
    }
}

static void DrawCentered(int y, const char *t, int s) {
    DrawTextScaled((kWidth - (int)strlen(t) * 8 * s) / 2, y, t, s);
}

/* Original art only, no game graphics (there is no ROM yet): the app icon's
 * sunset, sun and paw (tools/make_icon.py, same shapes in its 1024 units) and
 * the gold-framed brown panel of the stream layout. */
static uint32_t Mix(uint32_t a, uint32_t b, float t) {   /* t = 0: a, 1: b */
    uint32_t o = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        float ca = (float)(a >> sh & 255), cb = (float)(b >> sh & 255);
        o |= (uint32_t)(ca + (cb - ca) * t + 0.5f) << sh;
    }
    return o;
}

static uint32_t SkyColor(float t) {   /* gold sky, orange, red, dusk purple */
    static const float kAt[4] = { 0.0f, 0.45f, 0.75f, 1.0f };
    static const uint32_t kSky[4] = { 0xFFCF5C, 0xF2762E, 0xB8323A, 0x502462 };
    for (int i = 0; i < 3; i++)
        if (t <= kAt[i + 1]) return Mix(kSky[i], kSky[i + 1], (t - kAt[i]) / (kAt[i + 1] - kAt[i]));
    return kSky[3];
}

static void DrawRomBackground(uint32_t *px) {
    static const float kPaw[8][4] = {   /* cx, cy, rx, ry: main pad lobes, then toes */
        { 512, 640, 150, 118 }, { 398, 735, 122, 112 }, { 626, 735, 122, 112 }, { 512, 770, 120, 92 },
        { 262, 455, 74, 96 },   { 414, 345, 82, 108 },  { 610, 345, 82, 108 },  { 762, 455, 74, 96 } };
    const uint32_t kSun = 0xFFECAA, kPawInk = 0x241416, kGold = 0xF2C14E, kGoldD = 0x8A5416, kBrown = 0x221208;
    const float s = 44.0f / 632.0f, ox = 128.0f - 512.0f * s, oy = 2.0f - 230.0f * s;   /* emblem 44 px tall */
    for (int y = 0; y < kHeight; y++)
        for (int x = 0; x < kWidth; x++) {
            uint32_t c = SkyColor(0.8f * y / (kHeight - 1));   /* stops before the dusk purple */
            float ux = (x + 0.5f - ox) / s, uy = (y + 0.5f - oy) / s;   /* this pixel in icon units */
            float d2 = ((ux - 512) * (ux - 512) + (uy - 450) * (uy - 450)) / (300.0f * 300.0f);
            c = Mix(c, kSun, 0.45f * expf(-1.6f * d2));                  /* glow */
            int sun = 0, paw = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float qx = (x + (sx + 0.5f) / 4 - ox) / s, qy = (y + (sy + 0.5f) / 4 - oy) / s;
                    sun += (qx - 512) * (qx - 512) + (qy - 450) * (qy - 450) <= 220.0f * 220.0f;
                    for (int e = 0; e < 8; e++) {
                        float ex = (qx - kPaw[e][0]) / kPaw[e][2], ey = (qy - kPaw[e][1]) / kPaw[e][3];
                        if (ex * ex + ey * ey <= 1.0f) { paw++; break; }
                    }
                }
            c = Mix(c, kSun, sun / 16.0f);
            c = Mix(c, kPawInk, paw / 16.0f);
            px[y * kWidth + x] = c;
        }
    /* Panel: brown at 200/255 over the sky, gold line 2 px out, dark gold 4 px out. */
    const int x0 = 16, x1 = 239, y0 = 74, y1 = 195;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) px[y * kWidth + x] = Mix(px[y * kWidth + x], kBrown, 200.0f / 255.0f);
    for (int k = 0; k < 2; k++) {
        const int g = k ? 4 : 2;
        const uint32_t c = k ? kGoldD : kGold;
        for (int x = x0 - g; x <= x1 + g; x++) px[(y0 - g) * kWidth + x] = px[(y1 + g) * kWidth + x] = c;
        for (int y = y0 - g; y <= y1 + g; y++) px[y * kWidth + x0 - g] = px[y * kWidth + x1 + g] = c;
    }
    /* "Choose ROM..." bar: gold with a dark gold edge. */
    for (int y = 130; y < 148; y++)
        for (int x = 64; x < 192; x++)
            px[y * kWidth + x] = (y == 130 || y == 147 || x == 64 || x == 191) ? kGoldD : kGold;
}

static void DrawRomPrompt(void) {
    static uint32_t bg[kWidth * kHeight];
    static int bg_ready;
    if (!bg_ready) { DrawRomBackground(bg); bg_ready = 1; }
    memcpy(s_screen, bg, sizeof bg);
    Ink(0x22, 0x12, 0x08);
    DrawTextScaled(25, 51, "THE LION KING", 2);   /* shadow */
    Ink(0xF2, 0xC1, 0x4E);
    DrawTextScaled(24, 50, "THE LION KING", 2);
    Ink(0xFF, 0xEC, 0xAA);
    DrawCentered(82, "Game data not included.", 1);
    DrawCentered(94, "Choose your own copy of", 1);
    DrawCentered(106, "The Lion King (USA) ROM", 1);
    DrawCentered(118, "(.sfc or .smc).", 1);
    Ink(0x22, 0x12, 0x08);
    DrawCentered(135, "Choose ROM...", 1);
    if (s_rom_note[0]) {   /* a note takes the place of the two hint lines */
        Ink(0xFF, 0x8C, 0x64);
        for (int i = 0; i < 2; i++)
            if (s_rom_note[i]) DrawCentered(156 + 12 * i, s_rom_note[i], 1);
    } else {
        Ink(0xFF, 0xEC, 0xAA);
        DrawCentered(156, "Enter or click to choose,", 1);
        DrawCentered(168, "or drop it on this window.", 1);
    }
    Ink(0xFF, 0xEC, 0xAA);
    DrawCentered(180, "Esc quits.", 1);
}

/* ── Practice mode ──────────────────────────────────────────────────────── */
/* Reads WRAM only, never writes it, so emulation and recordings are the same
 * with it on or off. Timing follows SBDWolf's practice hack (timer.asm): the
 * level timer starts when the fade-in after a level load ends, counts frames
 * that are neither fading ($0056 bit 0) nor paused ($0A89), and stops on level
 * complete (the level number $7FFF9E changes with the load trigger $A692 set;
 * Pride Rock: $A6C2 set) or on a
 * death (lives $7FFFAA drop). Only a run that entered the level fresh (not a
 * respawn or a savestate) counts for best times, as the hack skips
 * checkpoints. F9 reloads an automatic savestate taken when the level's load
 * finished. */
enum { PR_IDLE, PR_ARMED, PR_RUNNING, PR_DONE, PR_DIED };
enum { kPrLevels = 10, kPrDiffs = 4 };   /* best times: levels 0-9 (as the hack), by difficulty */
static const char *const kPrLevelNames[kPrLevels] = {
    "Pridelands", "Monkeys", "Graveyard", "Stampede", "Exile",
    "Hakuna", "Destiny", "Be Prepared", "Return", "Pride Rock" };   /* short: toasts fit 256 px */
static struct {
    int st, level, fresh, eligible, loading, hook;
    int run_on, run_done, run_dirty;   /* run timer: everything from game start */
    long frames, lag, run_frames;
    uint16_t lvl, state, lives, fin, pad, cpx, cpy;
    uint8_t fade;
} pr;
static long s_best[kPrLevels][kPrDiffs];   /* frames, 0 = none */
/* Checkpoint splits: level time when the checkpoint ($7FFFA4/A6) changed, keyed by its position. */
typedef struct { int l, d; uint16_t x, y; long fr; } PrCp;
static PrCp s_cp_best[64];
static int s_cp_n;
/* TAS reference: 6987M (tapes/6987M.read.tape) measured with these same rules. */
static const long kTasLevel[kPrLevels] = { 1390, 7757, 4240, 4185, 1431, 4016, 4716, 2695, 2491, 3064 };
static const PrCp kTasCp[] = { { 0, 0, 0x04B0, 0x0070, 904 }, { 1, 0, 0x1270, 0x01E0, 4562 },
                               { 6, 0, 0x08C0, 0x0270, 1920 } };

static uint16_t Wram16(uint32_t off) { return (uint16_t)(g_ram[off] | g_ram[off + 1] << 8); }

/* ── Savestates and their sidecars (tlk_saveinfo.c) ────────────────────── */
static int s_level_loading = 1, s_level_on;   /* a level is on from the end of its load (AutosaveTrack) */

/* $7FFF9E changes on the title before the level loads, so a save with no level on or loading is the title's. */
static const char *LevelName(int lvl) {
    if (lvl == 0x0E || (!s_level_on && !s_level_loading)) return "Title";
    return lvl >= 0 && lvl < 14 ? kSelectNames[lvl] : "Unknown";
}

_Static_assert(sizeof TLK_BUILD_ID <= sizeof ((TlkSaveInfo *)0)->build, "the build id must fit the sidecar's field");
static char s_device[64];   /* --device */

/* The file's SHA-256 as hex into out[65]. Returns 0 when it can't be read. */
static int FileSha256(const char *path, char out[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t *buf = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (n == cap) {
            uint8_t *grown = realloc(buf, cap = cap ? cap * 2 : 1 << 19);
            if (!grown) { free(buf); fclose(f); return 0; }
            buf = grown;
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0) break;
    }
    int ok = !ferror(f);
    fclose(f);
    uint8_t h[32];
    if (ok) sha256_compute(buf, n, h);
    free(buf);
    for (int i = 0; ok && i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
    return ok;
}

/* Removes the json, writes the state and its picture, then the json again, so a json means the other two are whole.
 * A save that fails part way leaves no state, since a state with no json loads as an earlier build's. */
static int SaveStateFiles(const char *path) {
    char png[1100];
    tlk_saveinfo_remove(path);
    tlk_saveinfo_path(path, ".png", png, sizeof png);
    if (!tlk_state_save(path, (uint32_t)frame) || !WritePng(png, s_pixels, kWidth, kHeight, kWidth * kBpp)) {
        remove(path);
        return 0;
    }
    TlkSaveInfo info;
    memset(&info, 0, sizeof info);
    snprintf(info.build, sizeof info.build, "%s", TLK_BUILD_ID);
    snprintf(info.version, sizeof info.version, "%s", TLK_BUILD_VERSION);
    info.frame = frame;
    info.saved_unix = (long long)time(NULL);
    info.level = Wram16(0x1FF9E);
    snprintf(info.level_name, sizeof info.level_name, "%s", LevelName(info.level));
    info.lives = Wram16(0x1FFAA);
    snprintf(info.device, sizeof info.device, "%s", s_device);
    if (FileSha256(path, info.state_sha256) && tlk_saveinfo_write(path, &info)) return 1;
    fprintf(stderr, "cannot write the sidecar of %s\n", path);
    remove(path);
    return 0;
}

/* 0 when the state's sidecar names another build, whose snapshot this build would misread. */
static int StateFromThisBuild(const char *path) {
    TlkSaveInfo info;
    if (tlk_saveinfo_check(path, TLK_BUILD_ID, &info) != TLK_SAVE_OTHER_BUILD) return 1;
    fprintf(stderr, "%s was saved by build %s; this is %s\n", path, info.build, TLK_BUILD_ID);
    return 0;
}

static void PrTimesPath(char *out, size_t n) { SidePath("tlk_practice_times.txt", out, n); }
static void PrRestartPath(char *out, size_t n) { SidePath("tlk_practice_restart.state", out, n); }

/* "level difficulty frames" per line. */
static void PrLoadTimes(void) {
    char path[1100], line[64];
    PrTimesPath(path, sizeof path);
    memset(s_best, 0, sizeof s_best);
    s_cp_n = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        int l, d;
        unsigned x, y;
        long fr;
        if (sscanf(line, "cp %d %d %x %x %ld", &l, &d, &x, &y, &fr) == 5) {
            if (s_cp_n < 64 && fr > 0) s_cp_best[s_cp_n++] = (PrCp){ l, d, (uint16_t)x, (uint16_t)y, fr };
        } else if (sscanf(line, "%d %d %ld", &l, &d, &fr) == 3 && l >= 0 && l < kPrLevels && d >= 0 && d < kPrDiffs && fr > 0)
            s_best[l][d] = fr;
    }
    fclose(f);
}
static void PrSaveTimes(void) {
    char path[1100];
    PrTimesPath(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); return; }
    fprintf(f, "; tlk_sdl practice best times: level difficulty frames (60.0988 per second)\n"
               "; checkpoints: cp level difficulty x y frames\n");
    for (int l = 0; l < kPrLevels; l++)
        for (int d = 0; d < kPrDiffs; d++)
            if (s_best[l][d]) fprintf(f, "%d %d %ld\n", l, d, s_best[l][d]);
    for (int i = 0; i < s_cp_n; i++)
        fprintf(f, "cp %d %d %04X %04X %ld\n", s_cp_best[i].l, s_cp_best[i].d, s_cp_best[i].x, s_cp_best[i].y, s_cp_best[i].fr);
    fclose(f);
}

/* Frames as m:ss.cc of real time. */
static void PrFmt(char *out, size_t n, long frames) {
    long cs = (long)(frames * 100.0 / NTSC_FPS + 0.5);
    snprintf(out, n, "%ld:%02ld.%02ld", cs / 6000, cs / 100 % 60, cs % 100);
}

/* Signed difference, "+0:01.23" / "-0:01.23". */
static void PrDelta(char *out, size_t n, long diff) {
    char t[16];
    PrFmt(t, sizeof t, diff < 0 ? -diff : diff);
    snprintf(out, n, "%c%s", diff < 0 ? '-' : '+', t);
}

/* Take the current WRAM as the baseline, so the next frame sees no transition. */
static void PrSync(void) {
    pr.lvl = Wram16(0x1FF9E); pr.state = Wram16(0x0008); pr.lives = Wram16(0x1FFAA);
    pr.fin = Wram16(0xA6C2); pr.fade = g_ram[0x0056];
    pr.cpx = Wram16(0x1FFA4); pr.cpy = Wram16(0x1FFA6);
}

/* After a savestate load: time from here, not for best times. F9 sets eligible. */
static void PrAfterLoad(int eligible) {
    PrSync();
    pr.level = pr.lvl; pr.fresh = 0; pr.eligible = eligible; pr.loading = 0;
    pr.run_dirty = 1;
    pr.frames = 0; pr.lag = 0;
    pr.st = (pr.fade & 1) ? PR_ARMED : PR_RUNNING;
}

static void PrFinish(void) {
    char t[16], msg[64];
    PrFmt(t, sizeof t, pr.frames);
    pr.st = PR_DONE;
    int l = pr.level, d = Wram16(0x1FF92);
    if (l == 9) pr.run_done = 1;
    const char *name = l >= 0 && l < kPrLevels ? kPrLevelNames[l] : "Bonus";
    if (!pr.eligible || l < 0 || l >= kPrLevels || d < 0 || d >= kPrDiffs) {
        snprintf(msg, sizeof msg, "%s %s", name, t);
    } else if (!s_best[l][d] || pr.frames < s_best[l][d]) {
        long old = s_best[l][d];
        s_best[l][d] = pr.frames;
        PrSaveTimes();
        if (old) {
            char dt[16];
            PrFmt(dt, sizeof dt, old - pr.frames);
            snprintf(msg, sizeof msg, "%s %s best -%s", name, t, dt);
        } else snprintf(msg, sizeof msg, "%s %s best", name, t);
    } else {
        char dt[16];
        PrFmt(dt, sizeof dt, pr.frames - s_best[l][d]);
        snprintf(msg, sizeof msg, "%s %s +%s", name, t, dt);
    }
    Toast(msg);
}

/* Simba reached a checkpoint: level time so far against the best and the TAS. */
static void PrCheckpoint(uint16_t x, uint16_t y) {
    char t[16], dt[16], msg[64];
    int l = pr.level, d = Wram16(0x1FF92);
    PrFmt(t, sizeof t, pr.frames);
    snprintf(msg, sizeof msg, "CP %s", t);
    PrCp *b = NULL;
    for (int i = 0; i < s_cp_n; i++)
        if (s_cp_best[i].l == l && s_cp_best[i].d == d && s_cp_best[i].x == x && s_cp_best[i].y == y) b = &s_cp_best[i];
    if (pr.eligible && b && pr.frames >= b->fr) {
        PrDelta(dt, sizeof dt, pr.frames - b->fr);
        snprintf(msg, sizeof msg, "CP %s %s", t, dt);
    } else if (pr.eligible) {
        if (b) {
            PrDelta(dt, sizeof dt, pr.frames - b->fr);
            snprintf(msg, sizeof msg, "CP %s best %s", t, dt);
            b->fr = pr.frames;
        } else {
            for (size_t i = 0; i < sizeof kTasCp / sizeof kTasCp[0]; i++)
                if (kTasCp[i].l == l && kTasCp[i].x == x && kTasCp[i].y == y) {
                    PrDelta(dt, sizeof dt, pr.frames - kTasCp[i].fr);
                    snprintf(msg, sizeof msg, "CP %s TAS %s", t, dt);
                }
            if (s_cp_n < 64) s_cp_best[s_cp_n++] = (PrCp){ l, d, x, y, pr.frames };
        }
        PrSaveTimes();
    }
    Toast(msg);
}

/* Once per emulated frame, after RtlRunFrame. */
static void PracticeFrame(uint16_t pad) {
    uint16_t lvl = Wram16(0x1FF9E), state = Wram16(0x0008), lives = Wram16(0x1FFAA);
    uint16_t fin = Wram16(0xA6C2), pause = Wram16(0x0A89), demo = Wram16(0x1E03) & 0x8000;
    uint8_t fade = g_ram[0x0056];
    pr.pad = pad;
    uint16_t cpx = Wram16(0x1FFA4), cpy = Wram16(0x1FFA6);
    if (lvl != pr.lvl) {   /* run timer: starts leaving the title ($0E), stops back on it */
        if (pr.lvl == 0x0E && !demo) { pr.run_on = 1; pr.run_done = 0; pr.run_frames = 0; pr.run_dirty = lvl != 0; }
        if (lvl == 0x0E) { pr.run_on = 0; pr.run_frames = 0; }
    }
    if (pr.run_on && !pr.run_done) pr.run_frames++;
    if (lvl != pr.lvl) {   /* level complete ($A692 set), or game start / game over (not) */
        if (pr.st == PR_RUNNING && Wram16(0xA692)) PrFinish();
        else if (pr.st == PR_RUNNING || pr.st == PR_ARMED) pr.st = PR_IDLE;
        pr.fresh = 1;
    } else if (pr.st == PR_RUNNING && lvl == 9 && fin && !pr.fin) {
        PrFinish();                                   /* Pride Rock: the last hit on Scar */
    } else if (pr.st == PR_RUNNING && (cpx != pr.cpx || cpy != pr.cpy)) {
        PrCheckpoint(cpx, cpy);
    } else if (pr.st == PR_RUNNING && lives < pr.lives) {
        pr.st = PR_DIED;
        pr.fresh = 0;
    }
    if (state == 0 || state == 0x8000) pr.loading = 1;   /* $0008: 0 loading, 4 playing (6 in between) */
    if (state == 4 && pr.loading) {   /* a load just finished */
        pr.loading = 0;
        if (!demo && lvl != 0x0E) {     /* $0E: title */
            pr.st = PR_ARMED; pr.level = lvl; pr.eligible = pr.fresh;
            if (pr.fresh && lvl < kPrLevels) {
                char path[1100];
                PrRestartPath(path, sizeof path);
                SaveStateFiles(path);
            }
            pr.fresh = 0;
        }
    }
    if (pr.st == PR_ARMED && !(fade & 1)) { pr.st = PR_RUNNING; pr.frames = 0; pr.lag = 0; }
    if (pr.st == PR_RUNNING && !(fade & 1) && !pause) {
        pr.frames++;
        if (!s_polls_frame) pr.lag++;
    }
    pr.lvl = lvl; pr.state = state; pr.lives = lives; pr.fin = fin; pr.fade = fade;
    pr.cpx = cpx; pr.cpy = cpy;
}

/* Grey label, then the value in the current ink; returns the next x. */
static int PrLabel(int x, int y, const char *label) {
    uint32_t ink = s_ink;
    Ink(150, 150, 150);
    DrawText(x, y, label);
    s_ink = ink;
    return x + (int)strlen(label) * 8;
}

/* Two rows at the top, between the health meter (ends x~42) and the roar
 * meter (starts x~215): level time and T(AS), then R(UN) and L(AG), in fixed
 * columns so nothing jumps while the digits change. */
static void DrawPractice(void) {
    char t[16], lvl[16], tas[16], run[16], lag[16];
    if (pr.st == PR_IDLE) snprintf(t, sizeof t, "-:--.--");
    else PrFmt(t, sizeof t, pr.st == PR_ARMED ? 0 : pr.frames);
    snprintf(lvl, sizeof lvl, "%s%s", pr.st == PR_DIED ? "x" : "", t);
    tas[0] = run[0] = 0;
    if (pr.level >= 0 && pr.level < kPrLevels && pr.st != PR_IDLE) PrFmt(tas, sizeof tas, kTasLevel[pr.level]);
    if (pr.run_on) {
        PrFmt(t, sizeof t, pr.run_frames);
        snprintf(run, sizeof run, "%s%s", t, pr.run_dirty ? "*" : "");
    }
    snprintf(lag, sizeof lag, "%ld", pr.lag);
    enum { kX = 60, kY = 4 };   /* 17 characters wide, centred */
    Panel(kX - 2, kY - 2, 17 * 8 + 4, 20);
    if (pr.st == PR_DONE) Ink(120, 255, 120);
    else if (pr.st == PR_DIED) Ink(255, 120, 120);
    else Ink(255, 255, 255);
    DrawText(kX, kY, lvl);
    Ink(200, 200, 200);
    DrawText(PrLabel(kX + 9 * 8, kY, "T"), kY, tas);
    DrawText(PrLabel(kX, kY + 9, "R"), kY + 9, run);
    DrawText(PrLabel(kX + 12 * 8, kY + 9, "L"), kY + 9, lag);
    /* Inputs, bottom right: d-pad, face buttons, shoulders, Select (s), Start (S). */
    static const struct { char c; int bit; } kIn[] = {
        { '<', 6 }, { '^', 4 }, { 'v', 5 }, { '>', 7 }, { 'B', 0 }, { 'A', 8 }, { 'Y', 1 },
        { 'X', 9 }, { 'L', 10 }, { 'R', 11 }, { 's', 2 }, { 'S', 3 } };
    int n = (int)(sizeof kIn / sizeof kIn[0]), ix = 252 - n * 8, iy = 212;
    Panel(ix - 2, iy - 2, n * 8 + 4, 12);
    for (int i = 0; i < n; i++) {
        char g[2] = { kIn[i].c, 0 };
        if (pr.pad & (1u << kIn[i].bit)) Ink(255, 210, 80);
        else Ink(70, 70, 70);
        DrawText(ix + i * 8, iy, g);
    }
}

/* Level select: reload the power-on savestate and play the debug-menu
 * recipe of tlk-map/make_level_tape.py (task F): title -> Options -> B A R R Y
 * opens INVUL / LEVEL, each A on INVUL or LEVEL adds one, Start, then Up+Start
 * on the title starts at that level. Input only, no WRAM writes. */
static uint16_t s_macro[2048];
static int s_macro_n, s_macro_i;

static void MacroWait(int n) { while (n-- > 0 && s_macro_n < 2048) s_macro[s_macro_n++] = 0; }
static void MacroTap(uint16_t w) {   /* 2 frames held, 4 released */
    for (int i = 0; i < 2 && s_macro_n < 2048; i++) s_macro[s_macro_n++] = w;
    MacroWait(4);
}
static void BuildLevelMacro(int level, int invul) {
    enum { B = 1 << 0, Y = 1 << 1, START = 1 << 3, UP = 1 << 4, DOWN = 1 << 5, A = 1 << 8, R = 1 << 11 };
    s_macro_n = 0; s_macro_i = 0;
    MacroWait(700); MacroTap(DOWN); MacroWait(10); MacroTap(START); MacroWait(80);
    MacroTap(B); MacroWait(20); MacroTap(A); MacroWait(20); MacroTap(R); MacroWait(20);
    MacroTap(R); MacroWait(20); MacroTap(Y); MacroWait(60);
    if (invul) {   /* the cursor starts on LEVEL (measured): Up to INVUL */
        MacroTap(UP); MacroWait(20);
        for (int i = 0; i < invul; i++) { MacroTap(A); MacroWait(20); }
    }
    MacroTap(DOWN); MacroWait(20);
    for (int i = 0; i < level; i++) { MacroTap(A); MacroWait(20); }
    MacroWait(20); MacroTap(START); MacroWait(60); MacroTap(UP); MacroWait(20); MacroTap(START);
}

static void PrBootPath(char *out, size_t n) { SidePath("tlk_practice_boot.state", out, n); }
static int LoadStateLive(const char *path, uint32_t *saved_frame);
static void SlotLabels(void);
static int SaveSlot(int slot, char *msg, size_t n);
static int LoadSlot(int slot, char *msg, size_t n);
static void CloseMenu(void);
static void StartLabel(void);

static void PrStartLevel(int level) {
    char path[1100], msg[64];
    PrBootPath(path, sizeof path);
    if (LoadStateLive(path, NULL) <= 0) { Toast("Level select: no power-on state"); return; }
    BuildLevelMacro(level, s_sel_invul);
    s_sel_level = level;
    StartLabel();
    PrSync();
    pr.st = PR_IDLE; pr.fresh = 0; pr.loading = 0; pr.frames = 0; pr.lag = 0;
    pr.run_on = 0; pr.run_frames = 0;
    snprintf(msg, sizeof msg, "Loading %s", kSelectNames[level]);
    Toast(msg);
    CloseMenu();
}

/* Lag counting needs the pad-read hook (the same one --input-polled uses);
 * it only counts unless a polled tape is playing. Armed once, after SnesInit. */
static int s_snes_ready;
static void PrEnable(void) {
    if (!s_snes_ready) return;
    if (!pr.hook) {
        interp_bridge_add_pre_opcode_hook(0xC0A07C, PollHook);
        interp_bridge_add_pre_opcode_hook(0x00A07C, PollHook);
        g_tlk_aot_pad_read_hook = PollHookCompiled;
        pr.hook = 1;
    }
    PrLoadTimes();
    PrSync();
    pr.st = PR_IDLE;
}

/* ── Presenting ─────────────────────────────────────────────────────────── */
static void ApplyVideoConfig(void) { TlkVideoConfig(s_shader, s_aspect, s_smooth); }

/* After a preset loads: its parameters from the ini, on whichever renderer runs it. */
static void ApplyShaderParams(void) {
    for (int i = 0; i < s_shader_param_count; i++) {
#ifndef __ANDROID__
        if (s_gl_on) { snesrecomp_opengl_set_param(s_shader_params[i].name, s_shader_params[i].value); continue; }
#endif
        TlkGpuShaderSetParam(s_shader_params[i].name, s_shader_params[i].value);
    }
}

/* The SDL renderer's preset: the one named by s_shader, when the build compiled it in. */
static void ApplyGpuShader(void) {
    if (!s_gpu_shaders) return;
    if (!TlkGpuShaderSelect(ren, s_shader)) fprintf(stderr, "shader: %s isn't one this build can run on the SDL renderer\n", s_shader);
    else if (TlkGpuShaderActive() && ShaderIndex() < 0) {   /* the ini's own file, named like a bundled preset */
        fprintf(stderr, "shader: %s runs the bundled preset of that name; the SDL renderer runs only those\n", s_shader);
        Toast("Bundled shader runs, not yours");
    }
    ApplyShaderParams();
}

/* Whether a preset draws the picture. It gets the native 224 lines and draws its own scanlines. */
static int PresetOn(void) {
#ifndef __ANDROID__
    if (s_gl_on) return s_shader[0] != 0;
#endif
    return TlkGpuShaderActive();
}

/* sw x sh is the presented picture, native or HD; the maths runs on the
 * native size so integer scaling still counts game pixels. */
static void ComputeViewport(int sw, int sh, int dw, int dh, SnesDisplayViewport *vp) {
    if (s_wide_aspect > 0 && sh == kHeight && sw > kWidth) {   /* widescreen: its own shape */
        *vp = SnesDisplayAspect_FitViewport(s_wide_aspect, dw, dh);
        if (s_integer && vp->height >= kHeight) {   /* whole multiples of the game's lines */
            int h = vp->height / kHeight * kHeight, w = (int)(h * s_wide_aspect + 0.5);
            *vp = (SnesDisplayViewport){ (dw - w) / 2, (dh - h) / 2, w, h };
        }
        return;
    }
    if (sw > kWidth) { sh = sh * kWidth / sw; sw = kWidth; }
    SnesDisplayAspect_ComputeViewport(sw, sh, dw, dh, SnesDisplayAspect_Clamp(s_aspect), false,
                                      s_integer != 0, vp);
}

/* Window size for the scale and aspect: height = 224 * scale. */
static int WindowWidth(void) {
    /* Widescreen: the window takes the picture's shape (fit window starts at 16:9). */
    if (s_wide) return (int)(kHeight * s_scale * (s_wide == 2 ? 21.0 / 9.0 : 16.0 / 9.0) + 0.5);
    return SnesDisplayAspect_ComputeWindowWidth(kWidth, kHeight, kHeight * s_scale, SnesDisplayAspect_Clamp(s_aspect));
}
static void SizeWindow(void) {
    if (!s_fullscreen) SDL_SetWindowSize(win, WindowWidth(), kHeight * s_scale);
}

static int TurboHeld(void);

/* One column of the overlay, as tall as the picture on screen, stretched across it. */
static void DrawScanlines(const SDL_FRect *dst) {
    const int h = (int)dst->h;
    if (!s_scanlines || h < 2 * kHeight) return;   /* under two pixels a line there is no gap to draw */
    if (!s_scan_tex || s_scan_h != h || s_scan_pct != s_scanlines) {
        uint32_t *col = (uint32_t *)malloc((size_t)h * 4);
        if (s_scan_tex) SDL_DestroyTexture(s_scan_tex);
        s_scan_tex = col ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 1, h) : NULL;
        if (!s_scan_tex) { free(col); return; }
        TlkScanlineColumn(col, h, kHeight, s_scanlines);
        SDL_UpdateTexture(s_scan_tex, NULL, col, 4);
        free(col);
        SDL_SetTextureBlendMode(s_scan_tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(s_scan_tex, SDL_SCALEMODE_NEAREST);
        s_scan_h = h;
        s_scan_pct = s_scanlines;
    }
    SDL_RenderTexture(ren, s_scan_tex, NULL, dst);
}

/* --dump-window with the OpenGL presenter: read the next composited window
 * (shader and ImGui menu included) back before it is swapped. */
static const char *s_dump_req;
static int s_dump_ok;

#ifndef __ANDROID__
static void ReadBackWindow(int w, int h) {
    uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4), *row = (uint8_t *)malloc((size_t)w * 4);
    s_dump_ok = 0;
    if (px && row) {
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, px);
        for (int y = 0; y < h / 2; y++) {   /* GL rows run bottom-up */
            memcpy(row, px + (size_t)y * w * 4, (size_t)w * 4);
            memcpy(px + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
            memcpy(px + (size_t)(h - 1 - y) * w * 4, row, (size_t)w * 4);
        }
        s_dump_ok = WritePng(s_dump_req, px, w, h, w * 4);
    }
    free(px);
    free(row);
}

/* The presenter's overlay hook: the menu, drawn after the game picture (and
 * its shader) over the whole window, just before the swap. */
static void DrawOverlay(int w, int h) {
    if (s_menu_open && s_menu_imgui) TlkMenuImguiDraw(s_ui, &s_about);
    if (s_dump_req) ReadBackWindow(w, h);
}
#endif

/* (Re)binds the PPU's HD Mode 7 surface for s_hd_mode7. Takes effect from
 * the next frame drawn. */
static void ApplyHdMode7(void) {
    PpuBindMode7HdSurface(g_ppu, NULL, 0, 0, 0, 0, 0);
    free(s_hd);
    s_hd = NULL;
    int sc = s_hd_mode7;
    if (sc < 2) return;
    size_t pitch = (size_t)kWidth * sc * 4, cap = pitch * kHeight * sc;
    s_hd = (uint32_t *)calloc(1, cap);
    if (!s_hd || !PpuBindMode7HdSurface(g_ppu, s_hd, cap, pitch, kWidth, kHeight, (unsigned)sc)) {
        fprintf(stderr, "HD Mode 7: cannot bind a %dx surface\n", sc);
        free(s_hd);
        s_hd = NULL;
        s_hd_mode7 = 0;
    }
}

/* The HD picture into dst (pitch in bytes), with every overlay pixel (those
 * where s_screen differs from s_pixels) scaled up over it. */
static void ComposeHd(uint8_t *dst, int pitch) {
    const int sc = s_hd_mode7, w = kWidth * sc;
    for (int y = 0; y < kHeight * sc; y++) memcpy(dst + (size_t)y * pitch, s_hd + (size_t)y * w, (size_t)w * 4);
    for (int y = 0; y < kHeight; y++)
        for (int x = 0; x < kWidth; x++) {
            uint32_t p, o = s_screen[y * kWidth + x];
            memcpy(&p, s_pixels + (y * kWidth + x) * 4, 4);
            if (o == p) continue;
            for (int j = 0; j < sc; j++) {
                uint32_t *row = (uint32_t *)(dst + (size_t)(y * sc + j) * pitch) + x * sc;
                for (int i = 0; i < sc; i++) row[i] = o;
            }
        }
}

/* Width of the widescreen picture for the current setting and window, 0 when
 * the native picture is shown. Widescreen wins over HD Mode 7, which this game
 * never uses. */
static int WideWidth(void) {
    s_wide_aspect = 0;
    s_wide_extra = 0;
    if (!s_wide || !TlkWideEnabled()) return 0;
    double aspect = s_wide == 1 ? 16.0 / 9.0 : 21.0 / 9.0;
    if (s_wide == 3) {
        int dw = 0, dh = 0;
        SDL_GetWindowSizeInPixels(win, &dw, &dh);
        aspect = dw > 0 && dh > 0 ? (double)dw / dh : 16.0 / 9.0;
    }
    SnesDisplayFrame f = SnesDisplayAspect_ComputeAdaptiveFrame(kWidth, kHeight, TLK_WIDE_MAX_WIDTH, aspect,
                                                                SnesDisplayAspect_Clamp(s_aspect));
    if (f.width <= kWidth) return 0;
    s_wide_aspect = f.aspect;
    s_wide_extra = f.extra;
    return f.width;
}

/* The widescreen picture into dst (pitch in bytes), with every overlay pixel
 * (where s_screen differs from s_pixels) over its native centre. */
static void ComposeWide(uint8_t *dst, int pitch, int w) {
    const int extra = (w - kWidth) / 2;
    if (!TlkWideDraw(s_wide_px, w, s_wide_hud != 0)) {   /* nothing captured yet: native, centred */
        memset(s_wide_px, 0, (size_t)w * kHeight * 4);
        for (int y = 0; y < kHeight; y++) memcpy(s_wide_px + (size_t)y * w + extra, s_pixels + y * kWidth * 4, kWidth * 4);
    }
    for (int y = 0; y < kHeight; y++) {
        uint32_t *row = (uint32_t *)(dst + (size_t)y * pitch);
        memcpy(row, s_wide_px + (size_t)y * w, (size_t)w * 4);
        for (int x = 0; x < kWidth; x++) {
            uint32_t p, o = s_screen[y * kWidth + x];
            memcpy(&p, s_pixels + (y * kWidth + x) * 4, 4);
            if (o != p) row[extra + x] = o;
        }
    }
}

/* ── Rewind's filmstrip ─────────────────────────────────────────────────── */
static TlkRewind *s_rewind;   /* NULL: rewind is off */
static int s_rw_open, s_rw_sel;

#ifdef __ANDROID__
#define REWIND_HINT_STEP "D-pad 0.1 s   L/R 1 s"
#define REWIND_HINT_GO "A play from here   B back"
#else
#define REWIND_HINT_STEP "Left/Right 0.1 s   Up/Down 1 s"
#define REWIND_HINT_GO "Enter/A play   Esc/B back"
#endif

static uint32_t FromRgb565(uint16_t c) {
    uint32_t r = c >> 11 & 31, g = c >> 5 & 63, b = c & 31;
    return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

static void DrawThumb(const uint16_t *t, int x0, int y0, int w, int h) {
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            s_screen[(y0 + y) * kWidth + x0 + x] =
                FromRgb565(t[(y * TLK_REWIND_THUMB_H / h) * TLK_REWIND_THUMB_W + x * TLK_REWIND_THUMB_W / w]);
}

static void DrawBox(int x0, int y0, int w, int h, uint32_t c) {
    for (int x = x0; x < x0 + w; x++) s_screen[y0 * kWidth + x] = s_screen[(y0 + h - 1) * kWidth + x] = c;
    for (int y = y0; y < y0 + h; y++) s_screen[y * kWidth + x0] = s_screen[y * kWidth + x0 + w - 1] = c;
}

/* The selected moment fills the picture. Below it, the two before and the two after; older is to the left. */
static void DrawRewind(void) {
    enum { kThumbW = 48, kThumbH = 42, kGap = 3, kStripY = kHeight - kThumbH - 5 };
    DrawThumb(tlk_rewind_thumb(s_rewind, s_rw_sel), 0, 0, kWidth, kHeight);
    Panel(0, kStripY - 3, kWidth, kThumbH + 6);
    const int x0 = (kWidth - 5 * kThumbW - 4 * kGap) / 2;
    for (int i = 0; i < 5; i++) {
        const int back = s_rw_sel + 2 - i, x = x0 + i * (kThumbW + kGap);
        const uint16_t *t = tlk_rewind_thumb(s_rewind, back);
        if (!t) continue;
        DrawThumb(t, x, kStripY, kThumbW, kThumbH);
        if (back == s_rw_sel) {
            DrawBox(x - 2, kStripY - 2, kThumbW + 4, kThumbH + 4, 0xFFCF5C);
            DrawBox(x - 1, kStripY - 1, kThumbW + 2, kThumbH + 2, 0xFFCF5C);
        }
    }
    char t[32];
    const double back_s = (double)(tlk_rewind_frame(s_rewind, 0) - tlk_rewind_frame(s_rewind, s_rw_sel)) / NTSC_FPS;
    snprintf(t, sizeof t, s_rw_sel ? "Rewind  -%.1f s" : "Rewind  now", back_s);
    Panel(4, 4, kWidth - 8, 40);
    Ink(255, 207, 92);
    DrawText(10, 8, t);
    Ink(255, 255, 255);
    DrawText(10, 20, REWIND_HINT_STEP);
    DrawText(10, 32, REWIND_HINT_GO);
}

static void DrawTouchPad(int dw, int dh);

/* Shows s_pixels, or the rewind filmstrip, plus the overlay (menu when open, toast, turbo tag) and the touch pad. */
static void Present(void) {
    if (s_rom_prompt) DrawRomPrompt();   /* before the game starts: no PPU picture, WRAM or overlays yet */
    else {
        memcpy(s_screen, s_pixels, sizeof s_screen);
        if (s_rw_open) DrawRewind();
        if (s_practice && !s_menu_open && !s_rw_open) DrawPractice();
        if (!s_rw_open) DrawToast();
        if (TurboHeld() && !s_menu_open && !s_rw_open) {
            char t[8];
            snprintf(t, sizeof t, ">>%dx", s_turbo_speed);
            Panel(kWidth - 48, 4, 44, 16);
            Ink(255, 255, 255);
            DrawText(kWidth - 44, 8, t);
        }
        /* Without ImGui the same menu is drawn into the 256x224 picture. */
        if (s_menu_open && !s_menu_imgui) recomp_runtime_ui_render_argb8888(s_ui, s_screen, kWidth, kHeight, kWidth * 4);
    }
    const int sc = s_hd && !s_rom_prompt && !s_rw_open && !PresetOn() ? s_hd_mode7 : 1, ww = s_rom_prompt || s_rw_open ? 0 : WideWidth();
    const int tw = ww ? ww : kWidth * sc, th = ww ? kHeight : kHeight * sc;
#ifndef __ANDROID__
    if (s_gl_on) {
        uint8 *px;
        int pitch;
        s_gl.BeginDraw(tw, th, &px, &pitch);
        if (ww) ComposeWide(px, pitch, ww);
        else if (sc > 1) ComposeHd(px, pitch);
        else for (int y = 0; y < kHeight; y++) memcpy(px + (size_t)y * pitch, s_screen + y * kWidth, kWidth * 4);
        s_gl.EndDraw();
        return;
    }
#endif
    int dw = 0, dh = 0;
    SDL_GetCurrentRenderOutputSize(ren, &dw, &dh);
    SnesDisplayViewport vp;
    ComputeViewport(ww ? tw : kWidth, ww ? th : kHeight, dw, dh, &vp);
    SDL_FRect dst = { (float)vp.x, (float)vp.y, (float)vp.width, (float)vp.height };
    if (tex && (tex->w != tw || tex->h != th)) {   /* HD Mode 7 or widescreen changed: a texture of the new size */
        SDL_DestroyTexture(tex);
        tex = NULL;
    }
    if (!tex) {
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, tw, th);
        if (!tex) return;
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
    }
    const int shaded = TlkGpuShaderActive();
    SDL_SetTextureScaleMode(tex, (shaded ? TlkGpuShaderFilterLinear() : s_smooth) ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    if (ww || sc > 1) {
        void *px;
        int pitch;
        if (!SDL_LockTexture(tex, NULL, &px, &pitch)) return;
        if (ww) ComposeWide((uint8_t *)px, pitch, ww);
        else ComposeHd((uint8_t *)px, pitch);
        SDL_UnlockTexture(tex);
    } else SDL_UpdateTexture(tex, NULL, s_screen, kWidth * kBpp);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    if (shaded) TlkGpuShaderBegin(ren, tw, th, vp.width, vp.height);
    SDL_RenderTexture(ren, tex, NULL, &dst);
    if (shaded) SDL_SetGPURenderState(ren, NULL);
    else DrawScanlines(&dst);
    DrawTouchPad(dw, dh);
    if (s_menu_open && s_menu_imgui) TlkMenuImguiDraw(s_ui, &s_about);
    if (s_dump_req) {   /* --dump-window: the rendered window, as with OpenGL */
        SDL_Surface *shot = SDL_RenderReadPixels(ren, NULL), *xrgb = NULL;
        if (shot) xrgb = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_XRGB8888);
        s_dump_ok = xrgb && WritePng(s_dump_req, (const uint8_t *)xrgb->pixels, xrgb->w, xrgb->h, xrgb->pitch);
        SDL_DestroySurface(xrgb);
        SDL_DestroySurface(shot);
    }
    SDL_RenderPresent(ren);
}

static void SetVsync(void) {
    int on = (s_vsync && pace) ? 1 : 0;
#ifndef __ANDROID__
    if (s_gl_on) {
        snesrecomp_opengl_set_vsync(on);
        if (s_gl.Reconfigure) s_gl.Reconfigure();
        return;
    }
#endif
    SDL_SetRenderVSync(ren, on);
}

/* OpenGL 3.3 presenter when allowed and available, else the SDL renderer
 * (also what the dummy video driver gets, e.g. --selftest-remap). */
static int OpenVideo(void) {
    Uint32 flags = SDL_WINDOW_RESIZABLE | (s_fullscreen ? SDL_WINDOW_FULLSCREEN : 0);
    int w = WindowWidth(), h = kHeight * s_scale;
    ApplyVideoConfig();
#ifndef __ANDROID__
    if (s_opengl) {
        OpenGLRenderer_Create(&s_gl);   /* sets the GL 3.3 core attributes */
        win = SDL_CreateWindow("The Lion King", w, h, flags | SDL_WINDOW_OPENGL);
        /* Probe for a 3.3 context first: the presenter exits if it gets none. */
        SDL_GLContext probe = win ? SDL_GL_CreateContext(win) : NULL;
        if (probe) {
            SDL_GL_DestroyContext(probe);
            snesrecomp_opengl_set_vsync((s_vsync && pace) ? 1 : 0);
            snesrecomp_opengl_set_viewport(ComputeViewport);
            s_gl_on = s_gl.Initialize(win);
        }
        if (s_gl_on) ApplyShaderParams();
        if (s_gl_on) {   /* the presenter's context is current here */
            char font[1200];
            TlkAssetPath("assets/fonts/LatoLatin-Regular.ttf", font, sizeof font);
            s_menu_imgui = TlkMenuImguiInit(win, NULL, font, 18.0f);   /* recomp-ui's theme size */
            if (!s_menu_imgui) fprintf(stderr, "menu: Dear ImGui did not start; drawing it in the game picture\n");
            snesrecomp_opengl_set_overlay(DrawOverlay);
        }
        if (!s_gl_on) {
            fprintf(stderr, "OpenGL 3.3 unavailable (%s): plain SDL renderer, no shaders\n", SDL_GetError());
            if (win) SDL_DestroyWindow(win);
            win = NULL;
        }
    }
#endif
    if (!s_gl_on) {
        SDL_GL_ResetAttributes();
        win = SDL_CreateWindow("The Lion King", w, h, flags);
#ifdef __ANDROID__
        /* SDL's GPU renderer (Vulkan) runs the shader presets; a phone without it gets the default renderer. */
        ren = win ? SDL_CreateRenderer(win, "gpu") : NULL;
        if (!ren && win) ren = SDL_CreateRenderer(win, NULL);
#else
        ren = win ? SDL_CreateRenderer(win, NULL) : NULL;   /* SDL_RENDER_DRIVER=gpu picks the GPU renderer */
#endif
        if (!ren) { fprintf(stderr, "SDL window: %s\n", SDL_GetError()); return 0; }
        SDL_SetRenderVSync(ren, (s_vsync && pace) ? 1 : 0);
        /* The PPU leaves the top byte 0: an alpha format would draw every pixel transparent. */
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, kWidth, kHeight);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
        s_gpu_shaders = TlkGpuShaderInit(ren);
        ApplyGpuShader();
        char font[1200];
        TlkAssetPath("assets/fonts/LatoLatin-Regular.ttf", font, sizeof font);
        s_menu_imgui = TlkMenuImguiInit(win, ren, font, 18.0f);
        if (!s_menu_imgui) fprintf(stderr, "menu: Dear ImGui did not start; drawing it in the game picture\n");
    }
    return 1;
}

/* ── Live input ─────────────────────────────────────────────────────────── */
static uint16_t s_kbd_pad;
static SDL_Gamepad *s_pad;
static int s_pad_hold;   /* after the menu closes: ignore the pad until all of it is released */

static void OpenFirstGamepad(void) {
    if (s_pad) return;
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    if (ids && n > 0) {
        s_pad = SDL_OpenGamepad(ids[0]);
        if (s_pad) {
            char msg[64];
            snprintf(msg, sizeof msg, "Gamepad: %.50s", SDL_GetGamepadName(s_pad));
            Toast(msg);
        }
    }
    SDL_free(ids);
}

static uint16_t GamepadState(void) {
    if (!s_pad) return 0;
    uint16_t w = 0;
    for (int i = 0; i < kSnesButtons; i++)
        if (SDL_GetGamepadButton(s_pad, s_pad_btn[i])) w |= (uint16_t)(1u << i);
    const int dz = 16000;
    int ax = SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_LEFTX);
    int ay = SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_LEFTY);
    if (ax < -dz) w |= 1u << 6;
    if (ax > dz) w |= 1u << 7;
    if (ay < -dz) w |= 1u << 4;
    if (ay > dz) w |= 1u << 5;
    if (SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > dz) w |= 1u << 10;
    if (SDL_GetGamepadAxis(s_pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > dz) w |= 1u << 11;
    int any = w != 0 || SDL_GetGamepadButton(s_pad, SDL_GAMEPAD_BUTTON_GUIDE);
    if (s_pad_hold) {
        if (any) return 0;
        s_pad_hold = 0;
    }
    return w;
}

/* Turbo key or pad button held (the pad waits like GamepadState after the menu). */
static int TurboHeld(void) {
    return s_turbo_held || (s_pad && !s_pad_hold && SDL_GetGamepadButton(s_pad, s_pad_btn[kTurbo]));
}

/* ── Touchscreen pad (tlk_touch.c) ──────────────────────────────────────── */
enum { kMaxFingers = 10 };
static struct { SDL_FingerID id; TlkTouchFinger f; } s_fingers[kMaxFingers];
static int s_finger_n;
static int s_touchscreen;     /* a touchscreen is there, or a finger has been seen */
static SDL_AtomicInt s_background;   /* the app is off screen (Android); the loop takes no frames */

static bool SDLCALL WatchLifecycle(void *ud, SDL_Event *ev) {
    (void)ud;
    if (ev->type == SDL_EVENT_DID_ENTER_BACKGROUND) SDL_SetAtomicInt(&s_background, 1);
    if (ev->type == SDL_EVENT_WILL_ENTER_FOREGROUND) SDL_SetAtomicInt(&s_background, 0);
    return true;
}
static uint16_t s_touch_held;
static int s_touch_hold;   /* the menu closed under a finger: send the game no touch button until every finger lifts */

static int TouchShown(void) {
    if (s_gl_on) return 0;   /* the OpenGL presenter has no pass for it */
    if (s_menu_open && s_menu_imgui) return 0;   /* the menu takes taps */
    return s_touch_mode == 1 || (s_touch_mode == 0 && s_touchscreen && !s_pad);
}

/* Laid out clear of the system bars and the cutout. */
static void TouchLayoutNow(TlkTouchLayout *l, int dw, int dh) {
    SDL_Rect safe = { 0, 0, 0, 0 };
    int ww = 0, wh = 0;
    if (win && !(SDL_GetWindowSafeArea(win, &safe) && SDL_GetWindowSize(win, &ww, &wh))) ww = wh = 0;
    TlkTouchRect a = tlk_touch_area(dw, dh, ww, wh, safe.x, safe.y, safe.w, safe.h);
    tlk_touch_layout(l, a.x, a.y, a.w, a.h, tlk_touch_unit(win ? SDL_GetWindowDisplayScale(win) : 1.0f, s_touch_size));
}

static void RenderOutputSize(int *dw, int *dh) {
    *dw = *dh = 0;
    if (ren) SDL_GetCurrentRenderOutputSize(ren, dw, dh);
    else if (win) SDL_GetWindowSizeInPixels(win, dw, dh);
}

static uint16_t TouchPadState(void) {
    if (!TouchShown() || !s_finger_n) return s_touch_held = 0;
    int dw, dh;
    RenderOutputSize(&dw, &dh);
    TlkTouchLayout l;
    TouchLayoutNow(&l, dw, dh);
    TlkTouchFinger f[kMaxFingers];
    for (int i = 0; i < s_finger_n; i++) f[i] = s_fingers[i].f;
    return s_touch_held = tlk_touch_buttons(&l, f, s_finger_n);
}

static uint16_t TouchGameState(void) {
    uint16_t w = TouchPadState();
    if (s_touch_hold) {
        if (s_finger_n) return 0;
        s_touch_hold = 0;
    }
    return w;
}

static void TouchReset(void) {
    s_finger_n = 0;
    s_touch_held = 0;
}

static void OpenMenu(void);
static void CloseMenu(void);
static int RewindOn(void);
static int RewindOpen(void);
static void RewindClose(void);
static void TouchRewindInput(uint16_t before, uint16_t now);

/* While the menu is open the touch pad drives it, one input per press. */
static void TouchMenuInput(uint16_t before, uint16_t now) {
    static const struct { uint16_t bit; RecompRuntimeUiInput in; } kMap[] = {
        { TLK_PAD_UP, RECOMP_RUNTIME_UI_INPUT_UP }, { TLK_PAD_DOWN, RECOMP_RUNTIME_UI_INPUT_DOWN },
        { TLK_PAD_LEFT, RECOMP_RUNTIME_UI_INPUT_LEFT }, { TLK_PAD_RIGHT, RECOMP_RUNTIME_UI_INPUT_RIGHT },
        { TLK_PAD_A, RECOMP_RUNTIME_UI_INPUT_ACCEPT }, { TLK_PAD_B, RECOMP_RUNTIME_UI_INPUT_BACK },
        { TLK_PAD_START, RECOMP_RUNTIME_UI_INPUT_TOGGLE } };
    uint16_t pressed = now & (uint16_t)~before;
    for (size_t i = 0; i < SDL_arraysize(kMap); i++)
        if (pressed & kMap[i].bit) recomp_runtime_ui_handle_input(s_ui, kMap[i].in, 1, 0);
}

static SDL_Haptic *s_haptic;
static int s_haptic_tried, s_haptic_ticks;

/* The phone's vibrator, SDL's VIBRATOR_SERVICE haptic. Where there is none, as on a desktop, nothing ticks. */
static void HapticTick(void) {
    s_haptic_ticks++;
    if (!s_haptic_tried) {
        s_haptic_tried = 1;
        int n = 0;
        SDL_HapticID *ids = SDL_InitSubSystem(SDL_INIT_HAPTIC) ? SDL_GetHaptics(&n) : NULL;
        SDL_HapticID pick = 0;
        for (int i = 0; i < n && !pick; i++) {
            const char *name = SDL_GetHapticNameForID(ids[i]);
            if (name && !strcmp(name, "VIBRATOR_SERVICE")) pick = ids[i];
        }
        SDL_free(ids);
        s_haptic = pick ? SDL_OpenHaptic(pick) : NULL;
        if (s_haptic && !SDL_InitHapticRumble(s_haptic)) {
            SDL_CloseHaptic(s_haptic);
            s_haptic = NULL;
        }
    }
    if (s_haptic) SDL_PlayHapticRumble(s_haptic, 0.5f, 10);
}

static void HandleFinger(const SDL_TouchFingerEvent *te) {
    s_touchscreen = 1;
    int dw, dh;
    RenderOutputSize(&dw, &dh);
    float x = te->x * (float)dw, y = te->y * (float)dh;
    TlkTouchLayout l;
    TouchLayoutNow(&l, dw, dh);
    int i = 0;
    while (i < s_finger_n && s_fingers[i].id != te->fingerID) i++;
    uint16_t before = s_touch_held;
    if (te->type == SDL_EVENT_FINGER_UP || te->type == SDL_EVENT_FINGER_CANCELED) {
        if (i < s_finger_n) s_fingers[i] = s_fingers[--s_finger_n];
    } else if (i < s_finger_n) {
        s_fingers[i].f.x = x;
        s_fingers[i].f.y = y;
    } else if (te->type == SDL_EVENT_FINGER_DOWN) {
        if (TouchShown() && tlk_touch_on_menu(&l, x, y)) {
            if (s_rw_open) RewindClose();
            else if (s_menu_open) CloseMenu();
            else OpenMenu();
            return;
        }
        if (s_finger_n == kMaxFingers) return;
        s_fingers[s_finger_n].id = te->fingerID;
        s_fingers[s_finger_n].f = (TlkTouchFinger){ x, y, tlk_touch_on_dpad(&l, x, y) };
        s_finger_n++;
    }
    uint16_t now = TouchPadState();
    if (s_menu_open) TouchMenuInput(before, now);
    else if (s_rw_open) TouchRewindInput(before, now);
    else if (s_touch_haptics && !s_touch_hold && (now & (uint16_t)~before)) HapticTick();
}

/* A convex outline around (cx, cy), filled as a fan: n points, each from point(i). */
static void FillFan(float cx, float cy, int n, void (*point)(int i, const float *args, float *x, float *y),
                    const float *args, SDL_FColor c) {
    enum { kMax = 64 };
    SDL_Vertex v[kMax + 1];
    int idx[kMax * 3];
    if (n > kMax) n = kMax;
    v[0] = (SDL_Vertex){ { cx, cy }, c, { 0, 0 } };
    for (int i = 0; i < n; i++) {
        float x, y;
        point(i, args, &x, &y);
        v[i + 1] = (SDL_Vertex){ { x, y }, c, { 0, 0 } };
        idx[i * 3] = 0;
        idx[i * 3 + 1] = i + 1;
        idx[i * 3 + 2] = (i + 1) % n + 1;
    }
    SDL_RenderGeometry(ren, NULL, v, n + 1, idx, n * 3);
}

enum { kArc = 32 };

/* args: cx, cy, radius */
static void CirclePoint(int i, const float *a, float *x, float *y) {
    float t = (float)i * 2.0f * SDL_PI_F / kArc;
    *x = a[0] + a[2] * SDL_cosf(t);
    *y = a[1] + a[2] * SDL_sinf(t);
}

/* args: cx, cy, half the straight length, radius. Half the points round the right end, half the left. */
static void PillPoint(int i, const float *a, float *x, float *y) {
    int half = kArc / 2, right = i < half;
    float t = -SDL_PI_F / 2 + (float)(right ? i : i - half) * SDL_PI_F / (half - 1) + (right ? 0 : SDL_PI_F);
    *x = a[0] + (right ? a[2] : -a[2]) + a[3] * SDL_cosf(t);
    *y = a[1] + a[3] * SDL_sinf(t);
}

static void FillCircle(float cx, float cy, float rad, SDL_FColor c) {
    const float args[] = { cx, cy, rad };
    FillFan(cx, cy, kArc, CirclePoint, args, c);
}

static void FillPill(float cx, float cy, float w, float h, SDL_FColor c) {
    const float args[] = { cx, cy, SDL_max(0.0f, w / 2 - h / 2), h / 2 };
    FillFan(cx, cy, kArc, PillPoint, args, c);
}

/* SDL's 8x8 debug font, centred on (cx, cy) and scaled to `px` pixels tall. */
static void Label(float cx, float cy, float px, const char *text) {
    float sc = SDL_max(0.5f, px / 8.0f);
    SDL_SetRenderScale(ren, sc, sc);
    SDL_SetRenderDrawColor(ren, 255, 255, 255, 255);
    SDL_RenderDebugText(ren, cx / sc - 4.0f * (float)SDL_strlen(text), cy / sc - 4.0f, text);
    SDL_SetRenderScale(ren, 1.0f, 1.0f);
}

static void DrawTouchPad(int dw, int dh) {
    if (!TouchShown() || dw <= 0 || dh <= 0) return;
    TlkTouchLayout l;
    TouchLayoutNow(&l, dw, dh);
    float a = (float)s_touch_opacity / 100.0f;
    SDL_FColor idle = { 1, 1, 1, 0.35f * a }, held = { 1, 0.82f, 0.4f, 0.8f * a }, dark = { 0, 0, 0, 0.35f * a };
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    FillCircle(l.dpad_x, l.dpad_y, l.dpad_r, dark);
    float arm = 0.38f * l.dpad_r;
    static const struct { uint16_t bit; float dx, dy; } kArms[] = {
        { TLK_PAD_UP, 0, -1 }, { TLK_PAD_DOWN, 0, 1 }, { TLK_PAD_LEFT, -1, 0 }, { TLK_PAD_RIGHT, 1, 0 } };
    for (size_t i = 0; i < SDL_arraysize(kArms); i++)
        FillCircle(l.dpad_x + kArms[i].dx * 0.6f * l.dpad_r, l.dpad_y + kArms[i].dy * 0.6f * l.dpad_r, arm,
                   (s_touch_held & kArms[i].bit) ? held : idle);

    for (int i = 0; i < TLK_TOUCH_BUTTONS; i++) {
        const TlkTouchButton *b = &l.buttons[i];
        SDL_FColor c = (s_touch_held & b->bit) ? held : idle;
        if (b->shape == TLK_TOUCH_ROUND) FillCircle(b->x, b->y, b->w, c);
        else FillPill(b->x, b->y, b->w, b->h, c);
        float h = b->shape == TLK_TOUCH_ROUND ? b->w : b->h, w = b->shape == TLK_TOUCH_ROUND ? 2 * b->w : b->w;
        Label(b->x, b->y, SDL_min(0.6f * h, 0.8f * w / (float)SDL_strlen(b->label)), b->label);
    }

    FillCircle(l.menu_x, l.menu_y, l.menu_r, dark);
    SDL_SetRenderDrawColorFloat(ren, 1, 1, 1, 0.7f * a);
    for (int i = -1; i <= 1; i++) {
        SDL_FRect bar = { l.menu_x - 0.5f * l.menu_r, l.menu_y + (float)i * 0.35f * l.menu_r - 0.06f * l.menu_r,
                          l.menu_r, 0.12f * l.menu_r };
        SDL_RenderFillRect(ren, &bar);
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
}

/* ── Settings menu: recomp-ui's runtime menu ───────────────────────────── */
/* The rows, in order; sections appear in first-use order. Every change is
 * applied at once and saved to the ini (the menu calls MenuSave after it). */
enum { kSlots = 4 };
enum {
    R_SAVE0, R_LOAD0 = R_SAVE0 + kSlots,
    R_REWIND = R_LOAD0 + kSlots, R_SCALE, R_FULLSCREEN, R_VSYNC, R_ASPECT, R_DIM, R_OPACITY,
    R_SHADER, R_SCANLINES, R_HD_MODE7, R_WIDE, R_WIDE_HUD, R_WIDE_SPAWN, R_SMOOTH, R_INTEGER,
    R_AUDIO, R_VOLUME,
    R_TOUCH, R_TOUCH_SIZE, R_TOUCH_OPACITY, R_TOUCH_HAPTICS,
    R_LEVEL, R_INVUL, R_START, R_PRACTICE,
    R_BIND0, R_RESET = R_BIND0 + kBindings,
    R_RESUME, R_QUIT,
    R_ABOUT, R_AUTHOR, R_SOURCE, R_COUNT };

static const char *const kAspectChoices[] = { "4:3 TV", "8:7 pixel", "1:1" };
static const char *const kBindNames[kBindings] = {
    "B", "Y", "Select", "Start", "Up", "Down", "Left", "Right", "A", "X", "L", "R", "Turbo" };
/* Shader names, plus "custom" when the ini names a shader that is not a bundled preset. */
static const char *s_shader_names[kShaderCount + 1];
static char s_shader_custom[1024];
/* Binding rows show their binding in the label ("B:  Z  /  Bottom"). */
static char s_bind_label[kBindings][64];
/* Save states rows name what each slot holds ("Save 2:  Pride Rock  14:02"). */
static char s_slot_label[2 * kSlots][64];
static int s_slot_loadable[kSlots];
/* The level select's action row names the level it goes to. */
static char s_start_label[48];
/* About: the first row opens tlk_menu_imgui.cpp's About window (ImGui menu
 * only); the author and source rows open their page in the browser. */
#define AUTHOR_URL "https://kinduff.com"
#define SOURCE_URL "https://github.com/kinduff/TLKRecomp"

#define MENU_ROW(key, sec, label, desc, type, lo, hi, step, ch, n) \
    { key, sec, label, desc, RECOMP_RUNTIME_UI_##type, lo, hi, step, ch, n, NULL }
#define BIND_ROW(i) MENU_ROW("tlk.bind", "Controls", s_bind_label[i], \
    "Enter, then the new key or button.", ACTION, 0, 0, 0, NULL, 0)
/* A phone has no F keys, and draws without OpenGL. */
#ifdef __ANDROID__
#define SAVE_KEYS NULL
#define LOAD_KEYS NULL
#define REWIND_DESC "Go back to a moment of recent play."
#define TOUCH_AUTO "Auto: shown while no gamepad is connected."
#define SCANLINES_DESC "Gaps between lines, percent; 0 is off. Off while a shader is on."
#define SHADER_DESC "Picture filters. PVM looks like a Sony Trinitron monitor."
#else
#define SAVE_KEYS "Also F1-F4."
#define LOAD_KEYS "Also F5-F8."
#define REWIND_DESC "Go back to a moment of recent play. Also Backspace."
#define TOUCH_AUTO "Auto: shown on a touchscreen while no gamepad is connected. Needs opengl = 0 in the ini."
#define SCANLINES_DESC "Dark gaps between lines, percent; 0 is off. Needs opengl = 0 and no shader."
#define SHADER_DESC "Presets in assets/shaders; parameters are shader_param lines in the ini."
#endif
#define SAVE_ROW(i) MENU_ROW("tlk.save_slot", "Save states", s_slot_label[i], \
    SAVE_KEYS, ACTION, 0, 0, 0, NULL, 0)
#define LOAD_ROW(i) MENU_ROW("tlk.load_slot", "Save states", s_slot_label[kSlots + i], \
    LOAD_KEYS, ACTION, 0, 0, 0, NULL, 0)
static RecompRuntimeUiItem s_rows[R_COUNT] = {
    [R_SAVE0 + 0] = SAVE_ROW(0), [R_SAVE0 + 1] = SAVE_ROW(1), [R_SAVE0 + 2] = SAVE_ROW(2), [R_SAVE0 + 3] = SAVE_ROW(3),
    [R_LOAD0 + 0] = LOAD_ROW(0), [R_LOAD0 + 1] = LOAD_ROW(1), [R_LOAD0 + 2] = LOAD_ROW(2), [R_LOAD0 + 3] = LOAD_ROW(3),
    [R_REWIND] = MENU_ROW("tlk.rewind", "Save states", "Rewind", REWIND_DESC, ACTION, 0, 0, 0, NULL, 0),
    [R_SCALE] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_WINDOW_SCALE, "Display", "Window scale",
                         "Window height, times 224 pixels.", INT, 1, 8, 1, NULL, 0),
    [R_FULLSCREEN] = MENU_ROW("tlk.fullscreen", "Display", "Fullscreen",
                              "Also F11 or Alt+Enter.", BOOL, 0, 1, 1, NULL, 0),
    [R_VSYNC] = MENU_ROW("tlk.vsync", "Display", "Vsync",
                         "Pace to the display, not the 60.1 Hz clock.", BOOL, 0, 1, 1, NULL, 0),
    [R_ASPECT] = MENU_ROW("tlk.aspect", "Display", "Aspect",
                          "Picture shape: a TV, or square pixels.", CHOICE, 0, 2, 1, kAspectChoices, 3),
    [R_DIM] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_MENU_DIM, "Display", "Game dimming",
                       "How dark the game is behind the menu.", INT, 0, 100, 10, NULL, 0),
    [R_OPACITY] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_MENU_OPACITY, "Display", "Menu opacity",
                           "How solid the menu's background is.", INT, 0, 100, 10, NULL, 0),
    [R_SHADER] = MENU_ROW("tlk.shader", "Graphics", "Shader",
                          SHADER_DESC, CHOICE, 0, kShaderCount - 1, 1,
                          s_shader_names, kShaderCount),
    [R_SCANLINES] = MENU_ROW("tlk.scanlines", "Graphics", "Scanlines",
                             SCANLINES_DESC, INT, 0, 100, 10, NULL, 0),
    [R_HD_MODE7] = MENU_ROW("tlk.hd_mode7", "Graphics", "HD Mode 7",
                            "Mode 7 scenes drawn at a finer resolution. Off while a shader is on.", CHOICE, 0, 3, 1,
                            kHdMode7Choices, 4),
    [R_WIDE] = MENU_ROW("tlk.widescreen", "Graphics", "Widescreen",
                        "Experimental. Levels drawn wider; other screens stay 4:3.", CHOICE, 0, 3, 1, kWideChoices, 4),
    [R_WIDE_HUD] = MENU_ROW("tlk.widescreen_hud", "Graphics", "Widescreen HUD",
                            "Health, roar and lives in widescreen.", CHOICE, 0, 1, 1, kWideHudChoices, 2),
    [R_WIDE_SPAWN] = MENU_ROW("tlk.widescreen_enemies", "Graphics", "Widescreen enemies",
                              "Out of view: created beyond the wider picture. Changes the game.",
                              CHOICE, 0, 1, 1, kWideSpawnChoices, 2),
    [R_SMOOTH] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_LINEAR_FILTER, "Graphics", "Smooth",
                          "Bilinear filtering.", BOOL, 0, 1, 1, NULL, 0),
    [R_INTEGER] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_INTEGER_SCALE, "Graphics", "Integer scaling",
                           "Whole multiples of the game's pixels.", BOOL, 0, 1, 1, NULL, 0),
    [R_AUDIO] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_AUDIO, "Audio", "Audio",
                         "Sound on or off.", BOOL, 0, 1, 1, NULL, 0),
    [R_VOLUME] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_VOLUME, "Audio", "Volume",
                          "Percent.", INT, 0, 100, 10, NULL, 0),
    [R_TOUCH] = MENU_ROW("tlk.touch", "Touch", "Touch pad",
                         TOUCH_AUTO, CHOICE, 0, 2, 1, kTouchChoices, 3),
    [R_TOUCH_SIZE] = MENU_ROW("tlk.touch_size", "Touch", "Size",
                              "Percent.", INT, 50, 150, 10, NULL, 0),
    [R_TOUCH_OPACITY] = MENU_ROW("tlk.touch_opacity", "Touch", "Opacity",
                                 "Percent.", INT, 10, 100, 10, NULL, 0),
    [R_TOUCH_HAPTICS] = MENU_ROW("tlk.touch_haptics", "Touch", "Vibrate",
                                 "On a phone, a short vibration on each press.", BOOL, 0, 1, 1, NULL, 0),
    [R_LEVEL] = MENU_ROW("tlk.level", "Level select", "Level",
                         "Nothing happens until Start below.", CHOICE, 0, 13, 1, kSelectNames, 14),
    [R_INVUL] = MENU_ROW("tlk.invul", "Level select", "Invulnerable",
                         "The game's debug option. Applies on Start below.",
                         CHOICE, 0, 2, 1, kInvulNames, 3),
    [R_START] = MENU_ROW("tlk.start_level", "Level select", s_start_label,
                         "Press Enter/A: restarts the game at that level.", ACTION, 0, 0, 0, NULL, 0),
    [R_PRACTICE] = MENU_ROW("tlk.practice", "Practice", "Practice mode",
                            "Timer, lag, inputs, best times. F9 restarts.",
                            BOOL, 0, 1, 1, NULL, 0),
    [R_BIND0 + 0] = BIND_ROW(0),   [R_BIND0 + 1] = BIND_ROW(1),   [R_BIND0 + 2] = BIND_ROW(2),
    [R_BIND0 + 3] = BIND_ROW(3),   [R_BIND0 + 4] = BIND_ROW(4),   [R_BIND0 + 5] = BIND_ROW(5),
    [R_BIND0 + 6] = BIND_ROW(6),   [R_BIND0 + 7] = BIND_ROW(7),   [R_BIND0 + 8] = BIND_ROW(8),
    [R_BIND0 + 9] = BIND_ROW(9),   [R_BIND0 + 10] = BIND_ROW(10), [R_BIND0 + 11] = BIND_ROW(11),
    [R_BIND0 + 12] = BIND_ROW(12),
    [R_RESET] = MENU_ROW("tlk.reset_bindings", "Controls", "Reset defaults",
                         "Default keys and gamepad buttons.", ACTION, 0, 0, 0, NULL, 0),
    [R_RESUME] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_RESUME, "System", "Resume",
                          "Back to the game.", ACTION, 0, 0, 0, NULL, 0),
    [R_QUIT] = MENU_ROW(RECOMP_RUNTIME_UI_KEY_QUIT, "System", "Quit",
                        "Close the game. Press twice.", ACTION, 0, 0, 0, NULL, 0),
    [R_ABOUT] = MENU_ROW("tlk.about", "About", "Why this port exists",
                         "Enter/A to read.", ACTION, 0, 0, 0, NULL, 0),
    [R_AUTHOR] = MENU_ROW("tlk.author", "About", "By Alejandro AR",
                          "kinduff.com", ACTION, 0, 0, 0, NULL, 0),
    [R_SOURCE] = MENU_ROW("tlk.source", "About", "Source code",
                          "github.com/kinduff/TLKRecomp", ACTION, 0, 0, 0, NULL, 0),
};

static void StartLabel(void) {
    snprintf(s_start_label, sizeof s_start_label, "Start %s  [Enter/A]", kSelectNames[s_sel_level]);
}

static void BindLabels(void) {
    for (int i = 0; i < kBindings; i++) {
        if (s_key_wait && i == s_key_sel)
            snprintf(s_bind_label[i], sizeof s_bind_label[i], "%s:  press a key or button", kBindNames[i]);
        else
            snprintf(s_bind_label[i], sizeof s_bind_label[i], "%s:  %s  /  %s", kBindNames[i],
                     SDL_GetKeyName(s_keys[i]), PadName(s_pad_btn[i]));
    }
}

static void ApplyBackdrop(void) {
    recomp_runtime_ui_set_backdrop(s_ui, s_menu_dim / 100.0f, s_menu_opacity / 100.0f);
}

static void SetAudio(int on) {
    s_audio = on;
    if (s_audio && !astream) {
        if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
        SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, s_audio_rate };
        astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (astream) SDL_ResumeAudioStreamDevice(astream);
        else { fprintf(stderr, "audio: %s\n", SDL_GetError()); s_audio = 0; }
    } else if (!s_audio && astream) { SDL_DestroyAudioStream(astream); astream = NULL; }
}

static int MenuGet(void *ctx, const RecompRuntimeUiItem *item, int *v) {
    (void)ctx;
    switch ((int)(item - s_rows)) {
    case R_SCALE: *v = s_scale; break;
    case R_FULLSCREEN: *v = s_fullscreen; break;
    case R_VSYNC: *v = s_vsync; break;
    case R_ASPECT: *v = SnesDisplayAspect_Clamp(s_aspect); break;
    case R_DIM: *v = s_menu_dim; break;
    case R_OPACITY: *v = s_menu_opacity; break;
    case R_SHADER: { int sh = ShaderIndex(); *v = sh >= 0 ? sh : kShaderCount; break; }
    case R_SCANLINES: *v = s_scanlines; break;
    case R_HD_MODE7: *v = s_hd_mode7 ? s_hd_mode7 - 1 : 0; break;
    case R_WIDE: *v = s_wide; break;
    case R_WIDE_HUD: *v = s_wide_hud; break;
    case R_WIDE_SPAWN: *v = s_wide_spawn; break;
    case R_SMOOTH: *v = s_smooth; break;
    case R_INTEGER: *v = s_integer; break;
    case R_AUDIO: *v = s_audio; break;
    case R_VOLUME: *v = s_volume; break;
    case R_PRACTICE: *v = s_practice; break;
    case R_TOUCH: *v = s_touch_mode; break;
    case R_TOUCH_SIZE: *v = s_touch_size; break;
    case R_TOUCH_OPACITY: *v = s_touch_opacity; break;
    case R_TOUCH_HAPTICS: *v = s_touch_haptics; break;
    case R_LEVEL: *v = s_sel_level; break;
    case R_INVUL: *v = s_sel_invul; break;
    default: return 0;
    }
    return 1;
}

static int MenuSet(void *ctx, const RecompRuntimeUiItem *item, int v) {
    (void)ctx;
    int r = (int)(item - s_rows);
    switch (r) {
    case R_SCALE: s_scale = v; SizeWindow(); break;
    case R_FULLSCREEN: s_fullscreen = v; SDL_SetWindowFullscreen(win, s_fullscreen); break;
    case R_VSYNC: s_vsync = v; SetVsync(); break;
    case R_ASPECT: s_aspect = v; ApplyVideoConfig(); SizeWindow(); break;
    case R_DIM: s_menu_dim = v; ApplyBackdrop(); break;
    case R_OPACITY: s_menu_opacity = v; ApplyBackdrop(); break;
    case R_SHADER:
        snprintf(s_shader, sizeof s_shader, "%s", v < kShaderCount ? kShaders[v][0] : s_shader_custom);
        ApplyVideoConfig();
#ifndef __ANDROID__
        if (s_gl_on && s_gl.Reconfigure) { s_gl.Reconfigure(); ApplyShaderParams(); }
#endif
        ApplyGpuShader();
        break;
    case R_SCANLINES: s_scanlines = v; break;
    case R_HD_MODE7: s_hd_mode7 = v ? v + 1 : 0; ApplyHdMode7(); break;
    case R_WIDE: s_wide = v; TlkWideEnable(s_wide != 0); SizeWindow(); break;
    case R_WIDE_HUD: s_wide_hud = v; break;
    case R_WIDE_SPAWN: s_wide_spawn = v; break;
    case R_SMOOTH: s_smooth = v; ApplyVideoConfig(); break;
    case R_INTEGER: s_integer = v; break;
    case R_AUDIO: SetAudio(v); return s_audio == v;
    case R_VOLUME: s_volume = v; break;
    case R_PRACTICE:
        s_practice = v;
        if (s_practice) PrEnable();
        break;
    case R_TOUCH: s_touch_mode = v; break;
    case R_TOUCH_SIZE: s_touch_size = v; break;
    case R_TOUCH_OPACITY: s_touch_opacity = v; break;
    case R_TOUCH_HAPTICS: s_touch_haptics = v; break;
    case R_LEVEL: case R_INVUL:   /* not in the ini; 0 keeps this hint in place of "Saved" */
        if (r == R_LEVEL) s_sel_level = v;
        else s_sel_invul = v;
        StartLabel();
        recomp_runtime_ui_set_status(s_ui, "Now Enter/A on Start");
        return 0;
    default: return 0;
    }
    return 1;
}

static int MenuEnabled(void *ctx, const RecompRuntimeUiItem *item) {
    (void)ctx;
    switch ((int)(item - s_rows)) {
    case R_SHADER: return s_gl_on || s_gpu_shaders;
    case R_SCANLINES: return !s_gl_on && !PresetOn();
    case R_HD_MODE7: return !PresetOn();
    case R_ABOUT: return s_menu_imgui;
    case R_LOAD0: case R_LOAD0 + 1: case R_LOAD0 + 2: case R_LOAD0 + 3: return s_slot_loadable[item - s_rows - R_LOAD0];
    case R_REWIND: return RewindOn() && tlk_rewind_count(s_rewind) > 0;
    default: return 1;
    }
}

static void MenuSave(void *ctx) {
    (void)ctx;
    if (!SaveConfig()) recomp_runtime_ui_set_status(s_ui, "Cannot write the ini");
}

static void OpenMenu(void) { recomp_runtime_ui_open(s_ui); }
static void CloseMenu(void) { recomp_runtime_ui_close(s_ui); }

/* The menu opened or closed (by a key, a row, or the menu itself). */
static void MenuShown(void *ctx, int open) {
    (void)ctx;
    s_menu_open = open;
    s_key_wait = 0;
    s_about = 0;
    BindLabels();
    if (open) { s_kbd_pad = 0; s_turbo_held = 0; SlotLabels(); TlkMenuImguiOpened(); }
    else {
        s_pad_hold = 1;
        s_touch_hold = s_finger_n > 0;
    }
}

/* A Save states row: 1 when it loaded a slot, so the menu closes; a save keeps it open to show it saved. */
static int SlotRow(int r, char *msg, size_t n) {
    if (r < R_LOAD0) {
        SaveSlot(r - R_SAVE0 + 1, msg, n);
        return 0;
    }
    return LoadSlot(r - R_LOAD0 + 1, msg, n);
}

static int MenuRun(void *ctx, const RecompRuntimeUiItem *item) {
    (void)ctx;
    int r = (int)(item - s_rows);
    if (r >= R_BIND0 && r < R_BIND0 + kBindings) {   /* the next key or button press binds */
        s_key_sel = r - R_BIND0;
        s_key_wait = 1;
        BindLabels();
        return 0;
    }
    if (r >= R_SAVE0 && r < R_LOAD0 + kSlots) {
        char msg[64];
        if (!SlotRow(r, msg, sizeof msg)) { recomp_runtime_ui_set_status(s_ui, msg); return 0; }
        CloseMenu();
        Toast(msg);
        return 1;
    }
    switch (r) {
    case R_REWIND:
        CloseMenu();
        RewindOpen();
        return 1;
    case R_START: PrStartLevel(s_sel_level); return 1;
    case R_ABOUT: s_about = 1; return 0;
    case R_RESET:
        ResetBindings();
        BindLabels();
        MenuSave(NULL);
        return 1;
    case R_RESUME: CloseMenu(); return 1;
    case R_QUIT:
        if (!recomp_runtime_ui_confirm(s_ui, item, "Press again to quit")) return 0;
        running = 0;
        return 1;
    case R_AUTHOR: case R_SOURCE:
        if (SDL_OpenURL(r == R_AUTHOR ? AUTHOR_URL : SOURCE_URL)) return 1;
        recomp_runtime_ui_set_status(s_ui, "Cannot open the browser");
        return 0;
    default: return 0;
    }
}

/* A rebind finished: bind = 1 keeps the new key/button, 0 cancels. */
static void BindDone(int bind) {
    char msg[48];
    s_key_wait = 0;
    BindLabels();
    if (bind) {
        MenuSave(NULL);
        snprintf(msg, sizeof msg, "%.47s", s_bind_label[s_key_sel]);
    } else snprintf(msg, sizeof msg, "Cancelled");
    recomp_runtime_ui_set_status(s_ui, msg);
}

static void MenuCreate(void) {
    for (int i = 0; i < kShaderCount; i++) s_shader_names[i] = kShaders[i][1];
    if (s_shader[0] && ShaderIndex() < 0) {   /* keep the ini's own shader as a choice */
        snprintf(s_shader_custom, sizeof s_shader_custom, "%s", s_shader);
        s_shader_names[kShaderCount] = "custom";
        s_rows[R_SHADER].maximum = kShaderCount;
        s_rows[R_SHADER].choice_count = kShaderCount + 1;
    }
    BindLabels();
    StartLabel();
    SlotLabels();
    RecompRuntimeUiConfig c;
    memset(&c, 0, sizeof c);
    c.title = "The Lion King";
    c.subtitle = "Settings";
    c.items = s_rows;
    c.item_count = R_COUNT;
    c.callbacks.get_value = MenuGet;
    c.callbacks.set_value = MenuSet;
    c.callbacks.run_action = MenuRun;
    c.callbacks.is_enabled = MenuEnabled;
    c.callbacks.save = MenuSave;
    c.callbacks.visibility_changed = MenuShown;
    c.theme = "snes";
    c.accept_label = "Enter/A";
    c.back_label = "Esc/B";
#ifdef __ANDROID__
    c.presentation_flags = RECOMP_RUNTIME_UI_PRESENTATION_TOUCH_FRIENDLY;
#endif
    s_ui = recomp_runtime_ui_create(&c);
    ApplyBackdrop();
}

/* Opens the menu on a section by its place in the list (--menu-page). */
static void MenuOpenSection(int section) {
    OpenMenu();
    for (int i = 0; i < section; i++) recomp_runtime_ui_handle_input(s_ui, RECOMP_RUNTIME_UI_INPUT_DOWN, 1, 0);
    recomp_runtime_ui_handle_input(s_ui, RECOMP_RUNTIME_UI_INPUT_ACCEPT, 1, 0);
}
/* A section's place in the menu: the menu lists sections in the order their first row comes in s_rows. */
static int SectionOf(int row) {
    int n = 0;
    for (int i = 0; strcmp(s_rows[i].section, s_rows[row].section); i++) {
        int first = 1;
        for (int j = 0; j < i && first; j++) first = strcmp(s_rows[j].section, s_rows[i].section) != 0;
        n += first;
    }
    return n;
}

static void SlotLabels(void) {
    for (int i = 0; i < kSlots; i++) {
        char path[1100], what[48];
        SlotPath(i + 1, path, sizeof path);
        TlkSaveInfo info;
        FILE *f = fopen(path, "rb");
        if (f) fclose(f);
        int who = tlk_saveinfo_check(path, TLK_BUILD_ID, &info);
        s_slot_loadable[i] = f && who != TLK_SAVE_OTHER_BUILD;
        if (!f) snprintf(what, sizeof what, "empty");
        else if (who == TLK_SAVE_OTHER_BUILD) snprintf(what, sizeof what, "another build's");
        else if (who == TLK_SAVE_NO_INFO) snprintf(what, sizeof what, "saved");
        else {
            time_t t = (time_t)info.saved_unix;
            struct tm *lt = localtime(&t);
            snprintf(what, sizeof what, "%s  %02d:%02d", info.level_name, lt ? lt->tm_hour : 0, lt ? lt->tm_min : 0);
        }
        snprintf(s_slot_label[i], sizeof s_slot_label[i], "Save %d:  %s", i + 1, what);
        snprintf(s_slot_label[kSlots + i], sizeof s_slot_label[i], "Load %d:  %s", i + 1, what);
    }
}

/* ── Autosave ──────────────────────────────────────────────────────────── */
/* tlk_autosave.state, which the launcher's Continue loads: written on going to the background, on quitting,
 * and every autosave_seconds of play. Only at a place a player would resume, so a new game left on its
 * title keeps the last game's autosave. */
static char s_autosave_path[1100];   /* empty: autosave off */
static long s_autosave_played;       /* frames played since the last autosave or load */

/* $0008: 0 or $8000 while loading, then 4 or 6 in play. The title and the attract demo count as no level. */
static void AutosaveTrack(void) {
    uint16_t st = Wram16(0x0008), lvl = Wram16(0x1FF9E);
    int demo = (Wram16(0x1E03) & 0x8000) != 0;
    if (st == 0 || st == 0x8000) { s_level_loading = 1; s_level_on = 0; }
    if (st != 0 && st != 0x8000 && s_level_loading) { s_level_loading = 0; s_level_on = !demo && lvl != 0x0E; }
}

static int AutosaveSpot(void) { return s_level_on && s_macro_i >= s_macro_n; }

/* After a state load: count from here, and take whether a level is on from the state's RAM. */
static void AutosaveRestart(void) {
    s_autosave_played = 0;
    s_level_loading = 1;
    s_level_on = 0;
    AutosaveTrack();
}

static void Autosave(void) {
    if (!s_autosave_path[0] || s_autosave_played == 0 || !AutosaveSpot()) return;
    if (!SaveStateFiles(s_autosave_path)) { fprintf(stderr, "cannot write the autosave %s\n", s_autosave_path); return; }
    printf("autosave=%s at_frame=%ld\n", s_autosave_path, frame);
    s_autosave_played = 0;
}

static void AutosaveTick(void) {
    AutosaveTrack();
    if (s_level_on) s_autosave_played++;
    if (s_autosave_seconds > 0 && s_autosave_played >= (long)(s_autosave_seconds * NTSC_FPS)) Autosave();
}

/* Load a savestate during play (the slots, F9, level select, --load-at): 1 loaded, 0 none or unreadable, -1 from another build.
 * saved_frame, when given, gets the frame the state was saved at. */
static int LoadStateLive(const char *path, uint32_t *saved_frame) {
    uint32_t hf = 0;
    if (!StateFromThisBuild(path)) return -1;
    if (!tlk_state_load(path, &hf)) return 0;
    if (saved_frame) *saved_frame = hf;
    AutosaveRestart();
    TlkWideReset();
    if (input_path && !s_polled) frame = (long)hf;
    RecStop("a savestate was loaded (the recording replays only up to here)");
    if (s_rewind) tlk_rewind_clear(s_rewind);
    audio_acc = 0;
    if (astream) SDL_ClearAudioStream(astream);
    return 1;
}

/* ── Rewind ─────────────────────────────────────────────────────────────── */
static uint8_t *s_rw_buf;   /* one state, captured or restored */
static size_t s_rw_cap;
static uint64_t s_rw_ns, s_rw_captures;   /* for TLK_REWIND_STATS */

/* Neither a polled tape's read position nor level select's scripted input is in a state, so a rewind would desync
 * them. */
static int RewindOn(void) { return s_rewind && !s_polled && s_macro_i >= s_macro_n; }

static void RewindCapture(void) {
    const uint64_t t0 = SDL_GetTicksNS();
    const size_t n = tlk_state_save_mem(s_rw_buf, s_rw_cap, (uint32_t)frame);
    if (n && !tlk_rewind_push(s_rewind, s_rw_buf, n, frame, s_pixels))
        fprintf(stderr, "rewind: out of memory, older history dropped\n");
    s_rw_ns += SDL_GetTicksNS() - t0;
    s_rw_captures++;
}

/* Opens the filmstrip on the present, which it captures first.
 * 0 when rewind is off or there is nothing to go back to. */
static int RewindOpen(void) {
    if (!RewindOn()) { Toast(s_rewind ? "Can't rewind now" : "Rewind is off"); return 0; }
    if (!tlk_rewind_count(s_rewind) || tlk_rewind_frame(s_rewind, 0) != frame) RewindCapture();
    if (tlk_rewind_count(s_rewind) < 2) { Toast("Nothing to rewind to yet"); return 0; }
    s_rw_open = 1;
    s_rw_sel = 0;
    s_kbd_pad = 0;
    s_turbo_held = 0;
    return 1;
}

static void RewindStep(int older) { s_rw_sel = SDL_clamp(s_rw_sel + older, 0, tlk_rewind_count(s_rewind) - 1); }

static void RewindClose(void) {
    s_rw_open = 0;
    s_pad_hold = 1;
    s_touch_hold = s_finger_n > 0;
}

/* Loads entry `back`, then resets what the host tracks across frames, as a state load does. */
static int RewindTo(int back) {
    uint32_t hf = 0;
    const size_t n = tlk_rewind_state(s_rewind, back, s_rw_buf, s_rw_cap);
    if (!n || !tlk_state_load_mem(s_rw_buf, n, &hf)) {
        tlk_rewind_clear(s_rewind);
        return 0;
    }
    tlk_rewind_drop_newer(s_rewind, back);
    frame = (long)hf;
    AutosaveRestart();
    TlkWideReset();
    RecCut(frame);
    if (s_practice) PrAfterLoad(0);
    audio_acc = 0;
    if (astream) SDL_ClearAudioStream(astream);
    return 1;
}

static void RewindCommit(void) {
    if (s_rw_sel > 0) {
        char msg[48];
        const double back_s = (double)(tlk_rewind_frame(s_rewind, 0) - tlk_rewind_frame(s_rewind, s_rw_sel)) / NTSC_FPS;
        if (RewindTo(s_rw_sel)) snprintf(msg, sizeof msg, "Rewound %.1f s", back_s);
        else snprintf(msg, sizeof msg, "Rewind failed");
        Toast(msg);
    }
    RewindClose();
}

typedef enum { RW_OLDER, RW_NEWER, RW_OLDER_1S, RW_NEWER_1S, RW_PLAY, RW_BACK } RewindInput;

static void RewindHandle(RewindInput in) {
    enum { kPerSecond = 10 };   /* entries a second at one per kRewindEvery frames */
    switch (in) {
    case RW_OLDER: RewindStep(1); break;
    case RW_NEWER: RewindStep(-1); break;
    case RW_OLDER_1S: RewindStep(kPerSecond); break;
    case RW_NEWER_1S: RewindStep(-kPerSecond); break;
    case RW_PLAY: RewindCommit(); break;
    case RW_BACK: RewindClose(); break;
    }
}

/* A held step key repeats, to scrub. A repeat of any other key is the key that opened the filmstrip still held. */
static void RewindKey(SDL_Keycode k, int repeat) {
    if (k == SDLK_LEFT) RewindHandle(RW_OLDER);
    else if (k == SDLK_RIGHT) RewindHandle(RW_NEWER);
    else if (k == SDLK_DOWN || k == SDLK_PAGEDOWN) RewindHandle(RW_OLDER_1S);
    else if (k == SDLK_UP || k == SDLK_PAGEUP) RewindHandle(RW_NEWER_1S);
    else if (repeat) return;
    else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) RewindHandle(RW_PLAY);
    else if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE || k == SDLK_AC_BACK || k == SDLK_TAB) RewindHandle(RW_BACK);
}

static void RewindPadButton(SDL_GamepadButton b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: RewindHandle(RW_OLDER); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: RewindHandle(RW_NEWER); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: RewindHandle(RW_OLDER_1S); break;
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: RewindHandle(RW_NEWER_1S); break;
    case SDL_GAMEPAD_BUTTON_SOUTH:
    case SDL_GAMEPAD_BUTTON_START: RewindHandle(RW_PLAY); break;
    case SDL_GAMEPAD_BUTTON_EAST:
    case SDL_GAMEPAD_BUTTON_GUIDE: RewindHandle(RW_BACK); break;
    default: break;
    }
}

/* The touch pad, one input per press. */
static void TouchRewindInput(uint16_t before, uint16_t now) {
    static const struct { uint16_t bit; RewindInput in; } kMap[] = {
        { TLK_PAD_LEFT, RW_OLDER }, { TLK_PAD_RIGHT, RW_NEWER }, { TLK_PAD_DOWN, RW_OLDER_1S },
        { TLK_PAD_UP, RW_NEWER_1S }, { TLK_PAD_L, RW_OLDER_1S }, { TLK_PAD_R, RW_NEWER_1S },
        { TLK_PAD_A, RW_PLAY }, { TLK_PAD_START, RW_PLAY }, { TLK_PAD_B, RW_BACK } };
    const uint16_t pressed = now & (uint16_t)~before;
    for (size_t i = 0; i < SDL_arraysize(kMap) && s_rw_open; i++)
        if (pressed & kMap[i].bit) RewindHandle(kMap[i].in);
}

/* F1-F8 and the Save states rows. `msg` gets what happened, short enough for a toast. */
static int SaveSlot(int slot, char *msg, size_t n) {
    char path[1100];
    SlotPath(slot, path, sizeof path);
    int ok = SaveStateFiles(path);
    snprintf(msg, n, ok ? "Saved slot %d" : "Slot %d: save failed", slot);
    SlotLabels();
    return ok;
}
static int LoadSlot(int slot, char *msg, size_t n) {
    char path[1100];
    SlotPath(slot, path, sizeof path);
    int r = LoadStateLive(path, NULL);
    if (r > 0) {
        if (s_practice) PrAfterLoad(0);
        snprintf(msg, n, "Loaded slot %d", slot);
    } else snprintf(msg, n, r < 0 ? "Slot %d: from another build" : "Slot %d: no state", slot);
    return r > 0;
}

static void HandleKey(const SDL_KeyboardEvent *ke) {
    int down = ke->down;
    SDL_Keycode k = ke->key;
    if (s_rw_open) {
        if (down) RewindKey(k, ke->repeat);
        return;
    }
    if (s_menu_open) {
        if (!down) return;
        if (s_key_wait) {          /* rebinding: next key wins, Esc cancels */
            if (k != SDLK_ESCAPE) s_keys[s_key_sel] = k;
            BindDone(k != SDLK_ESCAPE);
            return;
        }
        if (s_about && k != SDLK_TAB) {   /* Tab still closes the whole menu */
            if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE || k == SDLK_RETURN || k == SDLK_KP_ENTER) s_about = 0;
            return;
        }
        RecompRuntimeUiInput in;
        if (k == SDLK_TAB) in = RECOMP_RUNTIME_UI_INPUT_TOGGLE;
        else if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE || k == SDLK_AC_BACK) in = RECOMP_RUNTIME_UI_INPUT_BACK;
        else if (k == SDLK_UP) in = RECOMP_RUNTIME_UI_INPUT_UP;
        else if (k == SDLK_DOWN) in = RECOMP_RUNTIME_UI_INPUT_DOWN;
        else if (k == SDLK_LEFT) in = RECOMP_RUNTIME_UI_INPUT_LEFT;
        else if (k == SDLK_RIGHT) in = RECOMP_RUNTIME_UI_INPUT_RIGHT;
        else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) in = RECOMP_RUNTIME_UI_INPUT_ACCEPT;
        else return;
        recomp_runtime_ui_handle_input(s_ui, in, 1, ke->repeat);
        return;
    }
    if (down && !ke->repeat) {
        if (k == SDLK_ESCAPE || k == SDLK_TAB || k == SDLK_AC_BACK) { OpenMenu(); return; }
        if (k == SDLK_BACKSPACE) { RewindOpen(); return; }
        if (k == SDLK_F11 || (k == SDLK_RETURN && (ke->mod & SDL_KMOD_ALT))) {
            s_fullscreen = !s_fullscreen;
            SDL_SetWindowFullscreen(win, s_fullscreen);
            return;
        }
        if (k == SDLK_F9 && s_practice) {
            char path[1100];
            PrRestartPath(path, sizeof path);
            if (LoadStateLive(path, NULL) > 0) { PrAfterLoad(1); Toast("Restart level"); }
            else Toast("No level start yet");
            return;
        }
        int fn = k >= SDLK_F1 && k <= SDLK_F8 ? (int)(k - SDLK_F1) : -1;
        if (fn >= 0) {
            char msg[64];
            if (fn >= 4 || (ke->mod & SDL_KMOD_SHIFT)) LoadSlot(fn % 4 + 1, msg, sizeof msg);
            else SaveSlot(fn % 4 + 1, msg, sizeof msg);
            Toast(msg);
            return;
        }
    }
    if (k == SDLK_RETURN && (ke->mod & SDL_KMOD_ALT)) return;
    if (k == s_keys[kTurbo]) s_turbo_held = down;
    for (int i = 0; i < kSnesButtons; i++)
        if (s_keys[i] == k) {
            if (down) s_kbd_pad |= (uint16_t)(1u << i);
            else s_kbd_pad &= (uint16_t)~(1u << i);
        }
}

/* Gamepad buttons drive the menu: Guide (or Back+Start) opens it; in it the
 * d-pad moves and changes values, South (A) selects, East (B) goes back,
 * Start or Guide closes. */
static void HandlePadButton(const SDL_GamepadButtonEvent *ge) {
    if (!ge->down) return;
    SDL_GamepadButton b = (SDL_GamepadButton)ge->button;
    if (s_rw_open) {
        RewindPadButton(b);
        return;
    }
    if (!s_menu_open) {
        int chord = (b == SDL_GAMEPAD_BUTTON_START && s_pad && SDL_GetGamepadButton(s_pad, SDL_GAMEPAD_BUTTON_BACK)) ||
                    (b == SDL_GAMEPAD_BUTTON_BACK && s_pad && SDL_GetGamepadButton(s_pad, SDL_GAMEPAD_BUTTON_START));
        if (b == SDL_GAMEPAD_BUTTON_GUIDE || chord) OpenMenu();
        return;
    }
    if (s_key_wait) {   /* rebinding: next gamepad button wins, Guide cancels */
        if (b != SDL_GAMEPAD_BUTTON_GUIDE) s_pad_btn[s_key_sel] = b;
        BindDone(b != SDL_GAMEPAD_BUTTON_GUIDE);
        return;
    }
    if (s_about && b != SDL_GAMEPAD_BUTTON_START && b != SDL_GAMEPAD_BUTTON_GUIDE) {
        if (b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_SOUTH) s_about = 0;
        return;
    }
    RecompRuntimeUiInput in;
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: in = RECOMP_RUNTIME_UI_INPUT_UP; break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: in = RECOMP_RUNTIME_UI_INPUT_DOWN; break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: in = RECOMP_RUNTIME_UI_INPUT_LEFT; break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: in = RECOMP_RUNTIME_UI_INPUT_RIGHT; break;
    case SDL_GAMEPAD_BUTTON_SOUTH: in = RECOMP_RUNTIME_UI_INPUT_ACCEPT; break;
    case SDL_GAMEPAD_BUTTON_EAST: in = RECOMP_RUNTIME_UI_INPUT_BACK; break;
    case SDL_GAMEPAD_BUTTON_START:
    case SDL_GAMEPAD_BUTTON_GUIDE: in = RECOMP_RUNTIME_UI_INPUT_TOGGLE; break;
    default: return;
    }
    recomp_runtime_ui_handle_input(s_ui, in, 1, 0);
}

static void HandleEvent(const SDL_Event *ev) {
    if (s_menu_open) TlkMenuImguiEvent(ev);   /* mouse and window state for ImGui */
    switch (ev->type) {
    case SDL_EVENT_QUIT: running = 0; break;
    case SDL_EVENT_GAMEPAD_ADDED: OpenFirstGamepad(); break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (s_pad && ev->gdevice.which == SDL_GetGamepadID(s_pad)) {
            SDL_CloseGamepad(s_pad); s_pad = NULL;
            Toast("Gamepad disconnected");
            OpenFirstGamepad();
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: HandlePadButton(&ev->gbutton); break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: HandleKey(&ev->key); break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: s_kbd_pad = 0; s_turbo_held = 0; break;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: HandleFinger(&ev->tfinger); break;
    default: break;
    }
}

/* ── --selftest-remap: drive the menu with synthetic SDL events ─────────── */
static int s_st_fail;
static void StCheck(int ok, const char *what) {
    printf("remap_selftest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_st_fail++;
}
static void StPump(void) {
    SDL_Event ev;
    SDL_UpdateJoysticks();
    while (SDL_PollEvent(&ev)) HandleEvent(&ev);
}
static void StKey(SDL_Keycode k, int down) {
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    ev.key.key = k;
    ev.key.down = down != 0;
    SDL_PushEvent(&ev);
    StPump();
}
static void StTap(SDL_Keycode k) { StKey(k, 1); StKey(k, 0); }
/* A key held down long enough to repeat. */
static void StKeyRepeat(SDL_Keycode k) {
    SDL_KeyboardEvent ke;
    SDL_zero(ke);
    ke.type = SDL_EVENT_KEY_DOWN;
    ke.key = k;
    ke.down = true;
    ke.repeat = true;
    HandleKey(&ke);
}
/* A ring of n made-up states, the newest at the present frame, so opening the filmstrip captures nothing. */
static void StFakeRing(int n) {
    uint8_t fake[64] = { 0 };
    if (!s_rewind) s_rewind = tlk_rewind_new(8);
    tlk_rewind_clear(s_rewind);
    for (int i = 0; i < n; i++) {
        fake[0] = (uint8_t)i;
        tlk_rewind_push(s_rewind, fake, sizeof fake, i * kRewindEvery, s_pixels);
    }
    frame = (n - 1) * kRewindEvery;
}
static void StPadEvent(SDL_GamepadButton b) {   /* button event without a device */
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    ev.gbutton.button = (Uint8)b;
    ev.gbutton.down = true;
    SDL_PushEvent(&ev);
    StPump();
}

/* A finger event at (x, y) in the window's pixels. */
static void StFinger(SDL_EventType type, SDL_FingerID id, float x, float y) {
    int dw, dh;
    RenderOutputSize(&dw, &dh);
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = type;
    ev.tfinger.fingerID = id;
    ev.tfinger.x = x / (float)dw;
    ev.tfinger.y = y / (float)dh;
    HandleEvent(&ev);
}

static int RemapSelfTest(void) {
    /* Save/reload goes to a scratch ini so the player's settings are never touched. */
    static char st_ini[512];
    const char *tmp = getenv("TMPDIR");
#ifdef _WIN32
    if (!tmp || !*tmp) tmp = getenv("TEMP");   /* no /tmp on Windows */
#endif
    snprintf(st_ini, sizeof st_ini, "%s/tlk_sdl_selftest.ini", tmp && *tmp ? tmp : "/tmp");
    s_cfg_path = st_ini;
    StCheck(!s_menu_open, "menu starts closed");
    StTap(SDLK_AC_BACK);
    StCheck(s_menu_open, "Android's Back opens the settings menu");
    StTap(SDLK_AC_BACK);
    StCheck(!s_menu_open, "Back again closes it");
    StKey(SDLK_Z, 1);
    StCheck(s_kbd_pad == 1u, "default Z presses B");
    StKey(SDLK_Z, 0);
    StTap(SDLK_TAB);
    StCheck(s_menu_open, "Tab opens the settings menu");
    for (int i = 0; i < SectionOf(R_BIND0); i++) StTap(SDLK_DOWN);
    StTap(SDLK_RETURN);
    StTap(SDLK_RETURN);
    StCheck(s_key_wait && s_key_sel == 0, "Controls opens on B, Enter waits for a key");
    StTap(SDLK_K);
    StCheck(!s_key_wait && s_keys[0] == SDLK_K, "K is now bound to B");
    StTap(SDLK_RETURN);
    StTap(SDLK_ESCAPE);
    StCheck(!s_key_wait && s_keys[0] == SDLK_K && s_menu_open, "Esc cancels a rebind and stays in the menu");

    /* Gamepad navigation and binding with button events. */
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StCheck(s_key_wait && s_key_sel == 1, "pad d-pad down + South rebinds Y");
    StPadEvent(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    StCheck(!s_key_wait && s_pad_btn[1] == SDL_GAMEPAD_BUTTON_LEFT_STICK, "pad L3 is now bound to Y");

    /* Every rebind is saved; Reset defaults is saved too. */
    ResetBindings();
    LoadConfig(s_cfg_path);
    StCheck(s_keys[0] == SDLK_K && s_pad_btn[1] == SDL_GAMEPAD_BUTTON_LEFT_STICK, "rebinds were saved to the ini");
    for (int i = 1; i < kBindings; i++) StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StCheck(s_keys[0] == SDLK_Z && s_pad_btn[1] == SDL_GAMEPAD_BUTTON_WEST, "Reset defaults restores Z / West");
    LoadConfig(s_cfg_path);
    StCheck(s_keys[0] == SDLK_Z && s_pad_btn[1] == SDL_GAMEPAD_BUTTON_WEST, "the reset was saved");
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_DOWN);   /* wraps to B */
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StTap(SDLK_K);
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StPadEvent(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    StCheck(s_keys[0] == SDLK_K && s_pad_btn[1] == SDL_GAMEPAD_BUTTON_LEFT_STICK,
            "down from Reset wraps to B; K and L3 bound again");
    StPadEvent(SDL_GAMEPAD_BUTTON_EAST);
    StCheck(s_menu_open && !s_key_wait, "pad East leaves Controls, menu stays open");

    /* Level select section, two up from Controls: works with practice off
     * (off here whatever the player's ini says). */
    s_practice = 0;
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_UP);
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_UP);
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    StCheck(!s_practice && s_sel_level == 13, "Left on Level wraps to the last level, practice off");
    StCheck(strstr(s_start_label, "Bug Hunt 3") != NULL, "the Start row names the level");
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    StCheck(s_sel_level == 0 && s_sel_invul == 2, "Left on Invulnerable wraps to infinite lives");
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    StCheck(s_sel_invul == 0, "Right wraps it back to off");
    StPadEvent(SDL_GAMEPAD_BUTTON_EAST);

    /* Practice section, one up from Controls. */
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    StCheck(s_practice, "Right turns practice mode on");
    s_practice = 0;
    LoadConfig(s_cfg_path);
    StCheck(s_practice, "practice mode was saved to the ini");
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    StCheck(!s_practice, "Left turns it off again");
    Present();   /* draws the menu once (the dummy driver has no OpenGL: the 256x224 path) */
    StPadEvent(SDL_GAMEPAD_BUTTON_START);
    StCheck(!s_menu_open, "pad Start closes the menu");
    StKey(SDLK_K, 1);
    StCheck(s_kbd_pad == 1u, "K now presses B in game");
    StKey(SDLK_K, 0);
    StKey(SDLK_Z, 1);
    StCheck(s_kbd_pad == 0, "Z no longer presses B");
    StKey(SDLK_Z, 0);

    /* Turbo: a binding on the Controls page, not a pad bit. */
    StKey(SDLK_GRAVE, 1);
    StCheck(TurboHeld() && s_kbd_pad == 0, "default ` holds turbo and presses no button");
    StKey(SDLK_GRAVE, 0);
    StCheck(!TurboHeld(), "releasing ` ends turbo");
    StTap(SDLK_TAB);
    StCheck(s_menu_open, "Tab reopens the menu");
    StTap(SDLK_DOWN);   /* the menu reopens on the last section, Practice */
    StTap(SDLK_RETURN);
    StTap(SDLK_UP);
    StTap(SDLK_UP);
    StTap(SDLK_RETURN);
    StCheck(s_key_wait && s_key_sel == kTurbo, "Up from B wraps past Reset to the turbo row");
    StTap(SDLK_T);
    StCheck(!s_key_wait && s_keys[kTurbo] == SDLK_T, "T is now bound to turbo");
    StTap(SDLK_TAB);
    StKey(SDLK_T, 1);
    StCheck(TurboHeld(), "T holds turbo in game");
    StKey(SDLK_T, 0);
    ResetBindings();
    StCheck(s_keys[kTurbo] == SDLK_GRAVE && s_pad_btn[kTurbo] == SDL_GAMEPAD_BUTTON_RIGHT_STICK,
            "defaults: turbo ` / R3");
    LoadConfig(s_cfg_path);
    StCheck(s_keys[kTurbo] == SDLK_T && s_keys[0] == SDLK_K, "ini reload restores turbo T");

    /* Esc backs out and closes; Quit takes two presses. */
    StTap(SDLK_TAB);
    StTap(SDLK_ESCAPE);
    StCheck(!s_menu_open && running, "Esc closes the menu (no longer quits)");
    StTap(SDLK_TAB);
    StTap(SDLK_DOWN);   /* Controls -> System */
    StTap(SDLK_RETURN);
    StTap(SDLK_DOWN);
    StTap(SDLK_RETURN);
    StCheck(running && s_menu_open, "first press on Quit only asks");
    StTap(SDLK_RETURN);
    StCheck(!running, "second press quits");
    running = 1;
    StTap(SDLK_ESCAPE);
    StTap(SDLK_ESCAPE);
    StCheck(!s_menu_open, "Esc twice backs out of System and closes");

    /* The touch pad, with fingers on its buttons where this window lays them out. */
    int touch_mode = s_touch_mode, touch_size = s_touch_size, touch_opacity = s_touch_opacity, touch_haptics = s_touch_haptics, dw, dh;
    s_touch_mode = 1;
    RenderOutputSize(&dw, &dh);
    TlkTouchLayout tl;
    TouchLayoutNow(&tl, dw, dh);
    const TlkTouchButton *tb = NULL, *ts = NULL;
    for (int i = 0; i < TLK_TOUCH_BUTTONS; i++) {
        if (tl.buttons[i].bit == TLK_PAD_B) tb = &tl.buttons[i];
        if (tl.buttons[i].bit == TLK_PAD_START) ts = &tl.buttons[i];
    }
    int ticks = s_haptic_ticks;
    StFinger(SDL_EVENT_FINGER_DOWN, 1, tb->x, tb->y);
    StCheck(TouchGameState() == TLK_PAD_B, "a finger on touch B presses B");
    StFinger(SDL_EVENT_FINGER_MOTION, 1, tb->x + 1, tb->y);
    StCheck(s_haptic_ticks == ticks + 1, "pressing B ticks once, and moving on it no more");
    StFinger(SDL_EVENT_FINGER_MOTION, 1, ts->x, ts->y);
    StCheck(TouchGameState() == TLK_PAD_START, "sliding it onto Start presses Start instead");
    StCheck(s_haptic_ticks == ticks + 2, "sliding onto Start ticks again");
    StFinger(SDL_EVENT_FINGER_UP, 1, ts->x, ts->y);
    StCheck(TouchGameState() == 0, "lifting it presses nothing");
    s_touch_haptics = 0;
    StFinger(SDL_EVENT_FINGER_DOWN, 1, tb->x, tb->y);
    StFinger(SDL_EVENT_FINGER_UP, 1, tb->x, tb->y);
    StCheck(s_haptic_ticks == ticks + 2, "with touch_haptics off a press does not tick");
    s_touch_haptics = 1;
    MenuSet(NULL, &s_rows[R_TOUCH_HAPTICS], 0);
    int shown_v = -1;
    MenuGet(NULL, &s_rows[R_TOUCH_HAPTICS], &shown_v);
    StCheck(!s_touch_haptics && shown_v == 0, "the Vibrate row sets and shows touch_haptics");
    s_touch_haptics = 1;
    StFinger(SDL_EVENT_FINGER_DOWN, 2, tl.dpad_x + tl.dpad_r, tl.dpad_y);
    StFinger(SDL_EVENT_FINGER_MOTION, 2, tl.dpad_x + 4 * tl.dpad_r, tl.dpad_y);
    StCheck(TouchGameState() == TLK_PAD_RIGHT, "a finger that slides off the d-pad keeps pressing right");
    StFinger(SDL_EVENT_FINGER_CANCELED, 2, 0, 0);
    StCheck(TouchGameState() == 0, "a cancelled finger presses nothing");
    int imgui = s_menu_imgui;
    s_menu_imgui = 0;   /* the menu drawn in the picture, which the pad drives */
    StFinger(SDL_EVENT_FINGER_DOWN, 3, tl.menu_x, tl.menu_y);
    StFinger(SDL_EVENT_FINGER_UP, 3, tl.menu_x, tl.menu_y);
    StCheck(s_menu_open, "the touch menu button opens the menu");
    StFinger(SDL_EVENT_FINGER_DOWN, 4, ts->x, ts->y);
    StCheck(!s_menu_open, "touch Start closes it");
    StCheck(TouchGameState() == 0, "touch Start still held after closing is not sent to the game");
    StFinger(SDL_EVENT_FINGER_UP, 4, ts->x, ts->y);
    TouchGameState();
    StCheck(imgui, "the ImGui menu started on the SDL renderer");
    s_menu_imgui = 1;   /* the ImGui menu, which takes taps */
    OpenMenu();
    StCheck(!TouchShown(), "the ImGui menu hides the touch pad");
    StFinger(SDL_EVENT_FINGER_DOWN, 4, ts->x, ts->y);
    StCheck(s_menu_open && TouchGameState() == 0, "a tap where Start was leaves the ImGui menu open");
    CloseMenu();   /* as its Resume button does, under the finger */
    StCheck(TouchGameState() == 0, "a finger that closed the ImGui menu is not sent to the game");
    ticks = s_haptic_ticks;
    StFinger(SDL_EVENT_FINGER_MOTION, 4, tb->x, tb->y);
    StCheck(s_haptic_ticks == ticks, "nor does it tick, sliding onto another button");
    StFinger(SDL_EVENT_FINGER_UP, 4, ts->x, ts->y);
    s_menu_imgui = imgui;
    TouchGameState();
    StFinger(SDL_EVENT_FINGER_DOWN, 5, ts->x, ts->y);
    StCheck(TouchGameState() == TLK_PAD_START, "after release, touch Start reaches the game again");
    StFinger(SDL_EVENT_FINGER_UP, 5, ts->x, ts->y);
    StFinger(SDL_EVENT_FINGER_DOWN, 6, tb->x, tb->y);
    TouchReset();
    StCheck(s_finger_n == 0 && s_touch_held == 0 && TouchGameState() == 0,
            "TouchReset drops every finger and held button");
    s_touch_mode = 2;
    StFinger(SDL_EVENT_FINGER_DOWN, 7, tb->x, tb->y);
    StCheck(TouchGameState() == 0, "with touch off a finger presses nothing");
    StFinger(SDL_EVENT_FINGER_UP, 7, tb->x, tb->y);
    s_touch_size = 150;
    s_touch_opacity = 70;
    s_touch_haptics = 0;
    SaveConfig();
    s_touch_mode = 0, s_touch_size = 100, s_touch_opacity = 40, s_touch_haptics = 1;
    LoadConfig(s_cfg_path);
    StCheck(s_touch_mode == 2 && s_touch_size == 150 && s_touch_opacity == 70 && !s_touch_haptics,
            "touch settings were saved to the ini");
    s_touch_mode = touch_mode, s_touch_size = touch_size, s_touch_opacity = touch_opacity, s_touch_haptics = touch_haptics;
    TouchReset();

    /* The picture's ini lines: scanlines and shader_param. */
    {
        int scanlines = s_scanlines, param_count = s_shader_param_count;
        s_scanlines = 70;
        s_shader_param_count = 1;
        snprintf(s_shader_params[0].name, sizeof s_shader_params[0].name, "BEAM_MAX");
        s_shader_params[0].value = 0.9f;
        SaveConfig();
        s_scanlines = 0;
        s_shader_param_count = 0;
        LoadConfig(s_cfg_path);
        StCheck(s_scanlines == 70 && s_shader_param_count == 1 && !strcmp(s_shader_params[0].name, "BEAM_MAX")
                && s_shader_params[0].value == 0.9f, "scanlines and shader_param were saved to the ini");
        char ini[1100];
        snprintf(ini, sizeof ini, "%s.selftest", s_cfg_path);
        FILE *f = fopen(ini, "w");
        if (f) {
            fputs("scanlines = 150\nshader_param = MASK 0.2\nshader_param = broken\nshader_param = MASK 0.4\n", f);
            fclose(f);
        }
        s_shader_param_count = 0;
        LoadConfig(ini);
        remove(ini);
        StCheck(s_scanlines == 100, "scanlines over 100 reads as 100");
        StCheck(s_shader_param_count == 1 && !strcmp(s_shader_params[0].name, "MASK") && s_shader_params[0].value == 0.4f,
                "a repeated shader_param keeps the last value, and a line without a value is dropped");
        s_scanlines = scanlines;
        s_shader_param_count = param_count;
        SaveConfig();
    }

#ifndef __ANDROID__
    /* A preset on the OpenGL presenter turns the Scanlines and HD Mode 7 rows off. */
    {
        char shader[sizeof s_shader];
        int gl_on = s_gl_on;
        snprintf(shader, sizeof shader, "%s", s_shader);
        s_gl_on = 1;
        snprintf(s_shader, sizeof s_shader, "%s", kShaders[1][0]);
        StCheck(!MenuEnabled(NULL, &s_rows[R_SCANLINES]) && !MenuEnabled(NULL, &s_rows[R_HD_MODE7]),
                "a preset turns the Scanlines and HD Mode 7 rows off");
        s_shader[0] = 0;
        StCheck(MenuEnabled(NULL, &s_rows[R_HD_MODE7]), "without a preset the HD Mode 7 row is on");
        s_gl_on = gl_on;
        snprintf(s_shader, sizeof s_shader, "%s", shader);
    }
#endif

    /* Save states rows, from sidecars written here: the emulator is not running, so nothing loads. */
    {
        char path[1100], msg[64];
        TlkSaveInfo info;
        memset(&info, 0, sizeof info);
        info.level = 4;
        snprintf(info.level_name, sizeof info.level_name, "Exile");
        for (int i = 1; i <= kSlots; i++) {
            SlotPath(i, path, sizeof path);
            remove(path);
            tlk_saveinfo_remove(path);
            if (i == 1) continue;   /* empty */
            FILE *f = fopen(path, "wb");
            if (f) fclose(f);
            snprintf(info.build, sizeof info.build, "%s", i == 3 ? "another" : TLK_BUILD_ID);
            if (i != 4) tlk_saveinfo_write(path, &info);   /* 4: no sidecar, as an earlier build leaves it */
        }
        SlotLabels();
        StCheck(!strcmp(s_slot_label[0], "Save 1:  empty") && !s_slot_loadable[0], "an empty slot says so and can't be loaded");
        StCheck(!strncmp(s_slot_label[kSlots + 1], "Load 2:  Exile  ", 16) && s_slot_loadable[1],
                "a slot from this build names its level and loads");
        StCheck(!strcmp(s_slot_label[kSlots + 2], "Load 3:  another build's") && !s_slot_loadable[2],
                "a slot from another build is greyed out");
        StCheck(!strcmp(s_slot_label[kSlots + 3], "Load 4:  saved") && s_slot_loadable[3], "a slot with no sidecar loads");
        StCheck(!MenuEnabled(NULL, &s_rows[R_LOAD0 + 2]) && MenuEnabled(NULL, &s_rows[R_LOAD0 + 1]), "the menu greys out what can't load");
        StCheck(!LoadSlot(3, msg, sizeof msg) && !strcmp(msg, "Slot 3: from another build"), "loading another build's slot is refused");
        StCheck(!LoadSlot(1, msg, sizeof msg) && !strcmp(msg, "Slot 1: no state"), "loading an empty slot is refused");
        StCheck(!SlotRow(R_LOAD0 + 2, msg, sizeof msg) && !strcmp(msg, "Slot 3: from another build"),
                "the Load 3 row loads slot 3, and reports it didn't when it can't");
        SlotPath(2, path, sizeof path);
        tlk_saveinfo_remove(path);
        SlotRow(R_SAVE0, msg, sizeof msg);
        StCheck(!strcmp(s_slot_label[1], "Save 2:  saved"), "a Save row refreshes every slot's label");
        for (int i = 1; i <= kSlots; i++) {
            SlotPath(i, path, sizeof path);
            remove(path);
            tlk_saveinfo_remove(path);
        }
        int autosave_seconds = s_autosave_seconds;
        s_autosave_seconds = 25;
        SaveConfig();
        s_autosave_seconds = 0;
        LoadConfig(s_cfg_path);
        StCheck(s_autosave_seconds == 25, "autosave_seconds was saved to the ini");
        s_autosave_seconds = autosave_seconds;
        StCheck(SectionOf(R_SAVE0) == 0, "Save states is the menu's first section");
    }

    /* Hotplug and live state with an SDL virtual gamepad. */
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.name = "tlk virtual pad";
    SDL_JoystickID vid = SDL_AttachVirtualJoystick(&desc);
    StCheck(vid != 0, "virtual gamepad attached");
    StPump();
    StCheck(s_pad != NULL, "hotplug event opened it");
    if (s_pad) {
        SDL_Joystick *js = SDL_GetGamepadJoystick(s_pad);
        s_pad_hold = 0;
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
        StPump();
        StCheck(GamepadState() == (1u << 1), "virtual L3 reads as Y");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_WEST, true);
        StPump();
        StCheck(GamepadState() == 0, "virtual West (old Y) reads nothing");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_WEST, false);
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_EAST, true);
        StPump();
        StCheck(GamepadState() == (1u << 8), "virtual East reads as A (default)");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_EAST, false);
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_RIGHT_STICK, true);
        StPump();
        StCheck(TurboHeld() && GamepadState() == 0, "virtual R3 holds turbo and presses no button");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_RIGHT_STICK, false);
        StPump();
        StCheck(!TurboHeld(), "releasing R3 ends turbo");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_GUIDE, true);
        StPump();
        StCheck(s_menu_open, "virtual Guide opens the menu");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_GUIDE, false);
        StPump();
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_START, true);
        StPump();
        StCheck(!s_menu_open, "virtual Start closes it");
        StCheck(GamepadState() == 0, "Start still held after closing is not sent to the game");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_START, false);
        StPump();
        GamepadState();
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_START, true);
        StPump();
        StCheck(GamepadState() == (1u << 3), "after release, Start reaches the game again");
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_START, false);
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_BACK, true);
        StPump();
        SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_START, true);
        StPump();
        StCheck(s_menu_open, "virtual Back+Start opens the menu");
        SDL_DetachVirtualJoystick(vid);
        StPump();
        StCheck(s_pad == NULL, "unplug closes it");
    }
    /* Rewind's inputs, over a ring of made-up states. They have no state header, so a commit fails to load and
     * empties the ring, which is how the checks below tell a commit from leaving. */
    if (s_menu_open) CloseMenu();
    StFakeRing(8);
    StTap(SDLK_BACKSPACE);
    StCheck(s_rw_open && s_rw_sel == 0, "Backspace opens the filmstrip on the present");
    StKeyRepeat(SDLK_BACKSPACE);
    StCheck(s_rw_open, "Backspace held down keeps it open");
    StTap(SDLK_LEFT);
    StTap(SDLK_LEFT);
    StTap(SDLK_RIGHT);
    StCheck(s_rw_sel == 1, "Left steps back, Right forward");
    StKeyRepeat(SDLK_LEFT);
    StCheck(s_rw_sel == 2, "Left held down keeps stepping");
    StTap(SDLK_DOWN);
    StCheck(s_rw_sel == 7, "Down goes back a second, stopping at the oldest");
    StTap(SDLK_UP);
    StCheck(s_rw_sel == 0, "Up comes forward a second, stopping at the present");
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    StCheck(s_rw_sel == 1, "pad d-pad left steps back");
    StTap(SDLK_Z);
    StCheck(s_rw_open && s_kbd_pad == 0, "a game key does nothing to the filmstrip or the game");
    s_pad_hold = 0;
    StTap(SDLK_ESCAPE);
    StCheck(!s_rw_open && tlk_rewind_count(s_rewind) == 8 && frame == 7 * kRewindEvery,
            "Esc leaves the ring and the frame as they were");
    StCheck(s_pad_hold, "after leaving, the pad waits to be released");
    StTap(SDLK_BACKSPACE);
    StTap(SDLK_LEFT);
    StTap(SDLK_RETURN);
    StCheck(!s_rw_open && tlk_rewind_count(s_rewind) == 0, "Enter commits the selection");
    StFakeRing(8);
    StTap(SDLK_TAB);
    StCheck(MenuEnabled(NULL, &s_rows[R_REWIND]), "the Rewind row is on with history to go back to");
    MenuRun(NULL, &s_rows[R_REWIND]);
    StCheck(!s_menu_open && s_rw_open, "the Rewind row closes the menu and opens the filmstrip");
    StPadEvent(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    StPadEvent(SDL_GAMEPAD_BUTTON_SOUTH);
    StCheck(!s_rw_open && tlk_rewind_count(s_rewind) == 0, "pad A commits the selection");
    StFakeRing(8);
    StTap(SDLK_BACKSPACE);
    TouchRewindInput(0, TLK_PAD_LEFT);
    StCheck(s_rw_sel == 1, "touch d-pad left steps back");
    TouchRewindInput(0, TLK_PAD_B);
    StCheck(!s_rw_open && tlk_rewind_count(s_rewind) == 8, "touch B leaves");
    StFakeRing(1);
    StTap(SDLK_BACKSPACE);
    StCheck(!s_rw_open, "with only the present in the ring there is nothing to open");
    StFakeRing(8);
    s_macro_n = 1;
    StTap(SDLK_BACKSPACE);
    StCheck(!s_rw_open && !MenuEnabled(NULL, &s_rows[R_REWIND]), "rewind is off while level select plays its input");
    s_macro_n = 0;
    s_polled = 1;
    StTap(SDLK_BACKSPACE);
    StCheck(!s_rw_open && !MenuEnabled(NULL, &s_rows[R_REWIND]), "rewind is off while a polled tape plays");
    s_polled = 0;
    tlk_rewind_free(s_rewind);
    s_rewind = NULL;
    frame = 0;

    char rec[600];
    snprintf(rec, sizeof rec, "%s.rec", st_ini);
    s_rec = fopen(rec, "w+b");
    s_rec_from = 100;
    for (int i = 0; i < 10; i++) fwrite("\1\0", 1, 2, s_rec);
    RecCut(104);
    fwrite("\2\0", 1, 2, s_rec);
    fflush(s_rec);
    StCheck(fseek(s_rec, 0, SEEK_END) == 0 && ftell(s_rec) == 10, "a rewind to the 5th frame keeps 4 words, then writes on");
    RecStop("self-test");
    remove(rec);

    ResetBindings();
    printf("remap_selftest: %s (%d failed)\n", s_st_fail ? "FAIL" : "PASS", s_st_fail);
    return s_st_fail ? 1 : 0;
}

/* ── WAV recorder ───────────────────────────────────────────────────────── */
static FILE *s_wav;
static uint32_t s_wav_frames, s_wav_limit;
static void Le32(FILE *f, uint32_t v) { uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; fwrite(b, 1, 4, f); }
static void Le16(FILE *f, uint16_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; fwrite(b, 1, 2, f); }
static void WavHeader(FILE *f, int rate, uint32_t frames) {
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); Le32(f, 36 + frames * 4); fwrite("WAVEfmt ", 1, 8, f);
    Le32(f, 16); Le16(f, 1); Le16(f, 2); Le32(f, (uint32_t)rate); Le32(f, (uint32_t)rate * 4);
    Le16(f, 4); Le16(f, 16); fwrite("data", 1, 4, f); Le32(f, frames * 4);
}

static void Usage(void) {
    fprintf(stderr,
        "usage: tlk_sdl --rom <path.sfc> [--config ini] [--scale N] [--fullscreen]\n"
        "               [--input tape | --input-polled tape | --input-raw rec] [--no-record] [--lle] [--interp-targets f]\n"
        "               [--frames N] [--hash-at a,b,..] [--dump-png path] [--no-pace]\n"
        "               [--no-audio] [--wav path [--wav-seconds S]]\n"
        "               [--save-at N state] [--load state] [--load-at N state] [--autosave state] [--device name] [--build-id]\n"
        "               [--menu-at N [--menu-page saves|controls|level|about]] [--selftest-remap]\n"
        "               [--rewind-at F:K[,F:K...]] [--rewind-view F:K]\n"
        "               [--speedrun off|practice] [--practice-level N [--invul N]] [--dump-window path]\n"
        "               [--list-drivers]\n"
        "Without --rom (or rom= in the ini) the .sfc/.smc files next to the binary and in the\n"
        "current directory are tried. Needs The Lion King (USA), CRC32 C8FBFAA8.\n");
}

/* Probe by creating a file: access(W_OK) is unreliable on Windows. */
static int CwdWritable(void) {
    FILE *f = fopen(".tlk_write_probe", "wb");
    if (!f) return 0;
    fclose(f);
    remove(".tlk_write_probe");
    return 1;
}

/* No --rom: try every .sfc/.smc next to the binary, then next to the ini
 * (beside the .AppImage, or the per-user folder), then in the current
 * directory, and take the first that verifies. Prints what was rejected. */
static uint8_t *FindRom(size_t *size, char *found, size_t found_n) {
    const char *base = SDL_GetBasePath();
    char *cwd = SDL_GetCurrentDirectory();
    char ini_dir[1100] = "";
    const char *sl = LastSep(s_cfg_path);
    if (sl) snprintf(ini_dir, sizeof ini_dir, "%.*s/", (int)(sl - s_cfg_path), s_cfg_path);
    const char *dirs[3] = { base ? base : "./", ini_dir, "./" };
    const char *real[3] = { dirs[0], ini_dir, cwd ? cwd : "./" };  /* to skip repeats */
    int tried = 0;
    for (int d = 0; d < 3; d++) {
        int repeat = !real[d][0];
        for (int e = 0; e < d && !repeat; e++) repeat = !strcmp(real[d], real[e]);
        if (repeat) continue;
        for (int pat = 0; pat < 2; pat++) {
            int n = 0;
            char **names = SDL_GlobDirectory(dirs[d], pat ? "*.smc" : "*.sfc", SDL_GLOB_CASEINSENSITIVE, &n);
            for (int i = 0; names && i < n; i++) {
                char path[2048], err[256];
                snprintf(path, sizeof path, "%s%s%s", dirs[d],
                         LastSep(dirs[d]) == dirs[d] + strlen(dirs[d]) - 1 ? "" : "/", names[i]);
                tried++;
                uint8_t *rom = TlkReadVerifiedRom(path, size, err, sizeof err);
                if (rom) {
                    snprintf(found, found_n, "%s", path);
                    SDL_free(names);
                    SDL_free(cwd);
                    return rom;
                }
                uint32_t crc = 0;
                FILE *f = fopen(path, "rb");
                if (f) {
                    uint8_t buf[65536];
                    size_t r;
                    crc = 0xffffffffu;
                    while ((r = fread(buf, 1, sizeof buf, f)) > 0) crc = CrcUpdate(crc, buf, r);
                    crc ^= 0xffffffffu;
                    fclose(f);
                }
                fprintf(stderr, "skipping %s: CRC32 %08X, not The Lion King (USA)\n", path, crc);
            }
            SDL_free(names);
        }
    }
    SDL_free(cwd);
    fprintf(stderr,
        "No ROM given and no matching ROM found (%d candidate%s checked) next to the binary\n"
        "(%s), next to the ini or in the current directory.\n"
        "Run: tlk_sdl --rom \"/path/to/Lion King, The (USA).sfc\"\n"
        "The ROM is not included. It must be The Lion King (USA), CRC32 C8FBFAA8\n"
        "(headered copies are accepted).\n", tried, tried == 1 ? "" : "s", dirs[0]);
    return NULL;
}

/* No ROM found: ask for one in the game window (DrawRomPrompt), verify it, and
 * remember it as rom= in the ini. Enter, a click or the pad's bottom button
 * opens the system file dialog (portal/zenity on Linux, native on Windows and
 * macOS); a file dropped on the window works too, which is the way in where no
 * dialog can open (a sandbox). A wrong file says so and waits for another.
 * Returns NULL when the player quits.
 * It is the game window and not a system message box because SDL's X11 box
 * has no WM_CLASS and, under a UTF-8 locale, a UTF8_STRING WM_NAME: the
 * AppImage catalog test (xdotool 3.20160805 and xwininfo on Ubuntu 22.04)
 * counted it as no window at all. */
typedef struct { SDL_AtomicInt done; int failed; char path[2048]; } PickState;

static void SDLCALL PickDone(void *ud, const char *const *files, int filter) {
    PickState *st = ud;
    (void)filter;
    st->path[0] = 0;
    st->failed = !files;
    if (!files) fprintf(stderr, "file dialog: %s\n", SDL_GetError());
    else if (files[0]) snprintf(st->path, sizeof st->path, "%s", files[0]);
    SDL_SetAtomicInt(&st->done, 1);
}

static uint8_t *RomPrompt(size_t *size, char *found, size_t found_n) {
    static const SDL_DialogFileFilter kFilters[] = {
        { "SNES ROM (*.sfc, *.smc)", "sfc;smc" }, { "All files", "*" } };
    static PickState st;   /* static: a dialog still open when the player quits answers into it later */
    int asking = 0;
    char path[2048] = "";
    uint8_t *rom = NULL;
    s_rom_prompt = 1;
    while (!rom) {
        int choose = 0, quit = 0;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit = 1; break;
            case SDL_EVENT_KEY_DOWN:
                if (ev.key.repeat) break;
                if (ev.key.key == SDLK_ESCAPE) quit = 1;
                else if (ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER || ev.key.key == SDLK_SPACE) choose = 1;
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (ev.button.button == SDL_BUTTON_LEFT) choose = 1;
                break;
            case SDL_EVENT_GAMEPAD_ADDED: OpenFirstGamepad(); break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || ev.gbutton.button == SDL_GAMEPAD_BUTTON_START) choose = 1;
                break;
            case SDL_EVENT_DROP_FILE:
                if (ev.drop.data) snprintf(path, sizeof path, "%s", ev.drop.data);
                break;
            default: break;
            }
        }
        if (quit) break;
        if (choose && !asking) {
            SDL_SetAtomicInt(&st.done, 0);
            asking = 1;
            SDL_ShowOpenFileDialog(PickDone, &st, win, kFilters, 2, NULL, false);
        }
        if (asking && SDL_GetAtomicInt(&st.done)) {
            asking = 0;
            if (st.path[0]) snprintf(path, sizeof path, "%s", st.path);
            else if (st.failed) {
                s_rom_note[0] = "No file dialog here. Drop";
                s_rom_note[1] = "the ROM on this window.";
            }
        }
        if (path[0]) {
            char err[256];
            rom = TlkReadVerifiedRom(path, size, err, sizeof err);
            if (rom) snprintf(found, found_n, "%s", path);
            else {
                fprintf(stderr, "%s: %s\n", err, path);
                s_rom_note[0] = "Not The Lion King (USA)";
                s_rom_note[1] = "ROM. Try another file.";
            }
            path[0] = 0;
        }
        Present();
        SDL_Delay(15);
    }
    s_rom_prompt = 0;
    return rom;
}

/* What is shown: with OpenGL the whole window as composited (shader and menu
 * included, at window size), else the 256x224 picture plus overlays. */
static void DumpWindow(const char *path) {
    int ok;
    if (s_gl_on || ren) {
        s_dump_req = path;
        Present();
        s_dump_req = NULL;
        ok = s_dump_ok;
    } else ok = WritePng(path, (const uint8_t *)s_screen, kWidth, kHeight, kWidth * 4);
    if (ok) printf("dump_window=%s\n", path);
    else fprintf(stderr, "dump-window: cannot write %s\n", path);
}

static void PrintHash(const uint8_t *data, size_t n) {
    uint8_t h[32];
    sha256_compute(data, n, h);
    for (int i = 0; i < 32; i++) printf("%02x", h[i]);
}

int main(int argc, char **argv) {
    const char *rom_path = NULL, *dump_png = NULL, *wav_path = NULL;
    const char *hash_at = NULL;
    const char *cfg_path = getenv("TLK_SDL_INI") ? getenv("TLK_SDL_INI") : "tlk_sdl.ini";
    const char *save_path = NULL, *load_path = NULL, *load_at_path = NULL;
#ifdef __ANDROID__
    /* GameActivity kills the process once main returns, so stdout never gets exit()'s flush.
     * Line buffering keeps a proof run's hashes. */
    setvbuf(stdout, NULL, _IOLBF, 0);
#endif
    long frames = 0, save_at = -1, load_at = -1, menu_at = -1;
    int practice_level = -1, menu_shown = 0;
    const char *dump_window = NULL;
    int cli_scale = 0, cli_fs = 0, no_audio = 0, no_record = 0;
    const char *record_path = NULL;
    double wav_seconds = 10.0;

    int selftest = 0, menu_page = -1;
    enum { kMaxCliRewinds = 16 };
    struct { long at; int back, view, done; } cli_rw[kMaxCliRewinds];
    int cli_rw_n = 0, rw_shown = 0;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--build-id")) {
            printf("%s %s\n", TLK_BUILD_ID, TLK_BUILD_VERSION);
            return 0;
        }
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--list-drivers")) {
            int v = SDL_GetVersion();
            printf("SDL %d.%d.%d (%s)\nvideo:", SDL_VERSIONNUM_MAJOR(v),
                   SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v), SDL_GetRevision());
            for (int d = 0; d < SDL_GetNumVideoDrivers(); d++) printf(" %s", SDL_GetVideoDriver(d));
            printf("\naudio:");
            for (int d = 0; d < SDL_GetNumAudioDrivers(); d++) printf(" %s", SDL_GetAudioDriver(d));
            printf("\n");
            return 0;
        }
    ResetBindings();
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--config") && i + 1 < argc) cfg_path = argv[i + 1];
    /* A .app started from Finder runs in /: no ini (or saves) can go there,
     * so they go to the per-user folder (~/Library/Application Support/TLKRecomp). */
    static char pref_ini[1100];
    if (!strcmp(cfg_path, "tlk_sdl.ini") && !getenv("TLK_SDL_INI") && !CwdWritable()) {
        char *pref = SDL_GetPrefPath("", "TLKRecomp");
        if (pref) {
            snprintf(pref_ini, sizeof pref_ini, "%stlk_sdl.ini", pref);
            cfg_path = pref_ini;
            SDL_free(pref);
        }
    }
    LoadConfig(cfg_path);
    s_cfg_path = cfg_path;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--rom") && v) { rom_path = v; i++; }
        else if (!strcmp(a, "--config") && v) i++;
        else if (!strcmp(a, "--input") && v) { input_path = v; i++; }
        else if (!strcmp(a, "--input-polled") && v) { input_path = v; s_polled = 1; i++; }
        else if (!strcmp(a, "--input-raw") && v) { input_path = v; s_raw_tape = 1; i++; }
        else if (!strcmp(a, "--no-record")) no_record = 1;
        else if (!strcmp(a, "--record") && v) { record_path = v; i++; }
        else if (!strcmp(a, "--lle")) setenv("SNESRECOMP_LLE_BOUNCE", "0", 1);
        else if (!strcmp(a, "--interp-targets") && v) { setenv("SNESRECOMP_LLE_INTERP_TARGET_FILE", v, 1); i++; }
        else if (!strcmp(a, "--frames") && v) { frames = strtol(v, NULL, 10); i++; }
        else if (!strcmp(a, "--hash-at") && v) { hash_at = v; i++; }
        else if (!strcmp(a, "--dump-png") && v) { dump_png = v; i++; }
        else if (!strcmp(a, "--wav") && v) { wav_path = v; i++; }
        else if (!strcmp(a, "--wav-seconds") && v) { wav_seconds = atof(v); i++; }
        else if (!strcmp(a, "--scale") && v) { cli_scale = atoi(v); i++; }
        else if (!strcmp(a, "--fullscreen")) cli_fs = 1;
        else if (!strcmp(a, "--no-pace")) pace = 0;
        else if (!strcmp(a, "--no-audio")) no_audio = 1;
        else if (!strcmp(a, "--save-at") && v && i + 2 < argc) { save_at = atol(v); save_path = argv[i + 2]; i += 2; }
        else if (!strcmp(a, "--load-at") && v && i + 2 < argc) { load_at = atol(v); load_at_path = argv[i + 2]; i += 2; }
        else if (!strcmp(a, "--load") && v) { load_path = v; i++; }
        else if (!strcmp(a, "--device") && v) { snprintf(s_device, sizeof s_device, "%s", v); i++; }
        else if (!strcmp(a, "--autosave") && v) { snprintf(s_autosave_path, sizeof s_autosave_path, "%s", v); i++; }
        else if (!strcmp(a, "--menu-at") && v) { menu_at = atol(v); i++; }
        else if (!strcmp(a, "--menu-page") && v) {
            menu_page = !strcmp(v, "saves") ? SectionOf(R_SAVE0)
                      : !strcmp(v, "controls") || !strcmp(v, "keys") ? SectionOf(R_BIND0)
                      : !strcmp(v, "level") ? SectionOf(R_LEVEL)
                      : !strcmp(v, "about") ? SectionOf(R_ABOUT) : -1;
            i++;
        }
        else if (!strcmp(a, "--selftest-remap")) selftest = 1;
        else if (!strcmp(a, "--speedrun") && v) { s_practice = !strcmp(v, "practice"); i++; }
        else if (!strcmp(a, "--practice-level") && v) { practice_level = atoi(v); i++; }
        else if (!strcmp(a, "--invul") && v) { s_sel_invul = atoi(v); if (s_sel_invul < 0 || s_sel_invul > 2) s_sel_invul = 0; i++; }
        else if (!strcmp(a, "--dump-window") && v) { dump_window = v; i++; }
        else if ((!strcmp(a, "--rewind-at") || !strcmp(a, "--rewind-view")) && v) {
            for (const char *q = v; *q && cli_rw_n < kMaxCliRewinds;) {
                char *end;
                long at = strtol(q, &end, 10);
                if (*end != ':') { Usage(); return 2; }
                int back = (int)strtol(end + 1, &end, 10);
                cli_rw[cli_rw_n].at = at;
                cli_rw[cli_rw_n].back = back;
                cli_rw[cli_rw_n].view = !strcmp(a, "--rewind-view");
                cli_rw[cli_rw_n].done = 0;
                cli_rw_n++;
                q = *end == ',' ? end + 1 : end;
                if (*end && *end != ',') { Usage(); return 2; }
            }
            i++;
        }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { Usage(); return 0; }
        else { Usage(); return 2; }
    }
    if (!rom_path && s_rom_cfg[0]) rom_path = s_rom_cfg;
    if (cli_scale > 0) s_scale = cli_scale;
    if (s_scale < 1 || s_scale > 16) s_scale = 3;
    if (cli_fs) s_fullscreen = 1;
    if (no_audio) s_audio = 0;
    if (s_volume < 0) s_volume = 0;
    if (s_volume > 100) s_volume = 100;

#ifdef __ANDROID__
    /* The loop pauses itself in the background (WatchLifecycle), at a frame boundary. */
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 3;
    }
    /* No sound library or device (a sandbox, a bare system) is not fatal: the
     * game runs silent. */
    int audio_ok = !s_audio || SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!audio_ok) fprintf(stderr, "audio: %s (continuing without sound)\n", SDL_GetError());
    SDL_AddEventWatch(WatchLifecycle, NULL);
    {
        int touch_devices = 0;
        SDL_free(SDL_GetTouchDevices(&touch_devices));
        s_touchscreen = touch_devices > 0;
    }

    size_t rom_size = 0;
    char err[256], found[2048];
    CrcInit();
    uint8_t *rom = NULL;
    /* The picker is for players: a scripted run (--frames, a tape, the self
     * test) or an explicit --rom fails with a message instead. */
    int interactive = !frames && !input_path && !selftest;
    if (rom_path) {
        rom = TlkReadVerifiedRom(rom_path, &rom_size, err, sizeof err);
        if (!rom) {
            fprintf(stderr, "%s: %s\nNeeds The Lion King (USA), CRC32 C8FBFAA8.\n", err, rom_path);
            if (rom_path != s_rom_cfg || !interactive) return 2;
        }
    }
    if (!rom) {
        rom = FindRom(&rom_size, found, sizeof found);
        if (!rom && interactive) {
            if (!OpenVideo()) return 3;
            rom = RomPrompt(&rom_size, found, sizeof found);
            if (rom) {
                snprintf(s_rom_cfg, sizeof s_rom_cfg, "%s", found);
                if (SaveConfig()) fprintf(stderr, "rom saved to %s\n", s_cfg_path);
            }
        }
        if (!rom) return 2;
        fprintf(stderr, "rom: %s\n", found);
    }
    if (input_path) {
        if (!LoadTape(input_path)) { fprintf(stderr, "cannot load tape %s\n", input_path); return 2; }
        fprintf(stderr, "input: %zu %s from %s\n", s_tape_frames, s_polled ? "polls" : "frames", input_path);
    }
    if (!win && !OpenVideo()) return 3;   /* already open when the ROM was asked for */
    MenuCreate();

    astream = NULL;
    /* The output rate is fixed for the session so turning audio on/off in the
     * menu does not change emulation (RtlRenderAudio runs either way below). */
    RtlSetAudioOutputRate(s_audio_rate);
    if (s_audio && audio_ok) {
        SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, s_audio_rate };
        astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (!astream) fprintf(stderr, "audio: %s (continuing without sound)\n", SDL_GetError());
        else SDL_ResumeAudioStreamDevice(astream);
    }
    if (wav_path) {
        s_wav = fopen(wav_path, "wb");
        if (!s_wav) { fprintf(stderr, "cannot write %s\n", wav_path); return 7; }
        WavHeader(s_wav, s_audio_rate, 0);
        s_wav_limit = (uint32_t)(wav_seconds * s_audio_rate);
    }
    OpenFirstGamepad();
    if (selftest) {
        int rc = RemapSelfTest();
        SDL_Quit();
        free(rom);
        return rc;
    }

    RtlRegisterGame(&kTlkGameInfo);
    if (!SnesInit(rom, (int)rom_size)) { fprintf(stderr, "snesrecomp rejected the ROM\n"); return 4; }
    ApplyHdMode7();
    TlkWideSetRom(rom, rom_size);
    TlkWideEnable(s_wide != 0);   /* after SnesInit: the interp bridge hook table is runtime state */
    if (s_polled) {
        interp_bridge_add_pre_opcode_hook(0xC0A07C, PollHook);
        interp_bridge_add_pre_opcode_hook(0x00A07C, PollHook);
        g_tlk_aot_pad_read_hook = PollHookCompiled; /* task CC: compiled $C0A05D / $C0A073 */
        pr.hook = 1;
    }
    s_snes_ready = 1;
    if (s_rewind_seconds > 0 && !s_polled) {
        s_rw_cap = tlk_state_bound();
        s_rw_buf = (uint8_t *)malloc(s_rw_cap);
        s_rewind = s_rw_buf ? tlk_rewind_new((int)(s_rewind_seconds * NTSC_FPS + 0.5) / kRewindEvery) : NULL;
        if (!s_rewind) fprintf(stderr, "rewind: out of memory, off\n");
    }

    frame = 0;
    if (!s_autosave_path[0] && interactive && s_autosave_seconds > 0)
        SidePath("tlk_autosave.state", s_autosave_path, sizeof s_autosave_path);
    if (load_path) {
        uint32_t hf = 0;
        if (StateFromThisBuild(load_path) && tlk_state_load(load_path, &hf)) {
            frame = (long)hf;
            AutosaveRestart();
            printf("loaded_state=%s at_frame=%ld\n", load_path, frame);
        } else {
            fprintf(stderr, "cannot load state %s\n", load_path);
            if (!interactive) return 8;
            load_path = NULL;   /* a player gets a new game, and the power-on state below */
            Toast("Can't resume: new game");
        }
    }
    if (!load_path && (interactive || practice_level >= 0)) {   /* power-on state for level select */
        char boot[1100];
        PrBootPath(boot, sizeof boot);
        SaveStateFiles(boot);
    }
    if (s_practice) PrEnable();
    /* --frames runs are scripted proof runs: they must not clobber a player's recording. */
    if (record_path || (!input_path && !load_path && !no_record && frames == 0)) {
        char rec[1100];
        const char *sl = LastSep(s_cfg_path);
        if (record_path) snprintf(rec, sizeof rec, "%s", record_path);
        else if (sl) snprintf(rec, sizeof rec, "%.*s/last_session.rec", (int)(sl - s_cfg_path), s_cfg_path);
        else snprintf(rec, sizeof rec, "last_session.rec");
        s_rec = fopen(rec, "wb");
        s_rec_from = frame;
        if (s_rec) fprintf(stderr, "recording input to %s (replay: --input-raw %s)\n", rec, rec);
    }

    const double audio_per_frame = s_audio_rate / NTSC_FPS;
    const int audio_target = (int)(audio_per_frame * 3);  /* ~50 ms device queue */
    audio_acc = 0;
    int16_t abuf[4096 * 2];
    unsigned long underruns = 0, late_resyncs = 0;

    const uint64_t period_ns = (uint64_t)(1e9 / NTSC_FPS + 0.5);
    uint64_t t_start = SDL_GetTicksNS(), deadline = t_start;
    long frame_start = frame;
    running = 1;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) HandleEvent(&ev);
        if (!running) break;

        if (SDL_GetAtomicInt(&s_background)) {
            Autosave();   /* Android may end the process from here on */
            if (astream) SDL_PauseAudioStreamDevice(astream);
            while (running && SDL_GetAtomicInt(&s_background))
                if (SDL_WaitEventTimeout(&ev, 100)) HandleEvent(&ev);
            if (astream) { SDL_ClearAudioStream(astream); SDL_ResumeAudioStreamDevice(astream); }
            TouchReset();
            deadline = SDL_GetTicksNS();
            continue;
        }

        if (s_menu_open || s_rw_open) {   /* paused: keep presenting the menu or the filmstrip */
            Present();
            if (dump_window && (menu_shown || rw_shown)) { DumpWindow(dump_window); running = 0; }   /* --menu-at, --rewind-view */
            SDL_Delay(16);
            deadline = SDL_GetTicksNS();
            continue;
        }
        int macro = s_macro_i < s_macro_n;   /* level select: fast-forward its input */
        uint32_t pad = macro ? s_macro[s_macro_i++]
                     : input_path ? (s_polled ? TapePolled() : TapeFrame(frame))
                                  : (uint32_t)(s_kbd_pad | GamepadState() | TouchGameState());
        if (s_rec) {
            uint8_t b[2] = { (uint8_t)pad, (uint8_t)(pad >> 8) };
            fwrite(b, 1, 2, s_rec);
            if (frame % 60 == 0) fflush(s_rec);  /* keep it usable after a crash */
        }
        TlkWideSetSpawnLead(s_wide_spawn && WideWidth() ? s_wide_extra : 0);
        RtlRunFrame(pad);
        PpuBeginDrawing(g_ppu, s_pixels, kWidth * kBpp, kPpuRenderFlags_NewRenderer);
        kTlkGameInfo.draw_ppu_frame();
        TlkWideEndFrame(s_pixels);
        frame++;
        if (s_practice) PracticeFrame((uint16_t)pad);
        AutosaveTick();
        if (RewindOn() && frame % kRewindEvery == 0) RewindCapture();
        s_polls_frame = 0;
        if (g_fail) { fprintf(stderr, "runtime failure (g_fail) at frame %ld\n", frame); break; }
        if (save_path && frame == save_at) {
            if (!SaveStateFiles(save_path)) { fprintf(stderr, "cannot save state %s\n", save_path); return 8; }
            printf("saved_state=%s at_frame=%ld\n", save_path, frame);
        }
        if (load_at_path && frame == load_at) {
            uint32_t hf = 0;
            const long from = frame;
            if (LoadStateLive(load_at_path, &hf) <= 0) { fprintf(stderr, "cannot load state %s\n", load_at_path); return 8; }
            printf("loaded_state=%s at_frame=%ld -> %u\n", load_at_path, from, hf);
            frame = (long)hf;
            if (s_practice) PrAfterLoad(0);
            load_at_path = NULL;   /* once */
            Toast("Loaded state");
        }
        for (int i = 0; i < cli_rw_n; i++) {
            if (cli_rw[i].done || frame != cli_rw[i].at) continue;
            cli_rw[i].done = 1;
            const long from = frame;
            if (!RewindOpen()) { printf("rewind_refused at_frame=%ld\n", from); break; }
            s_rw_sel = SDL_min(cli_rw[i].back, tlk_rewind_count(s_rewind) - 1);
            if (cli_rw[i].view) { rw_shown = 1; break; }
            RewindCommit();
            printf("rewound at_frame=%ld -> %ld\n", from, frame);
            break;
        }
        if (practice_level >= 0) { PrStartLevel(practice_level % 14); practice_level = -1; }
        if (menu_at >= 0 && frame == menu_at) {
            if (menu_page >= 0) MenuOpenSection(menu_page);
            if (menu_page == SectionOf(R_ABOUT)) recomp_runtime_ui_handle_input(s_ui, RECOMP_RUNTIME_UI_INPUT_ACCEPT, 1, 0);
            else OpenMenu();
            menu_shown = 1;
            menu_at = -1;
        }

        if (hash_at) {
            /* list built once, any length (a fixed 1024-byte buffer silently dropped frames past ~2260). */
            static char *list;
            if (!list) {
                size_t n = strlen(hash_at) + 3;
                list = malloc(n);
                if (list) snprintf(list, n, ",%s,", hash_at);
            }
            char key[32];
            snprintf(key, sizeof key, ",%ld,", frame);
            if (list && strstr(list, key)) {
                printf("frame=%ld frame_sha256=", frame); PrintHash(s_pixels, sizeof s_pixels);
                printf(" wram_sha256="); PrintHash(g_ram, 0x20000); printf("\n");
                fflush(stdout);
            }
        }

        /* Turbo: only every s_turbo_speed-th frame is shown and paced, and the
         * sound is muted (still rendered, so the resampler keeps up). */
        int turbo = macro ? 30 : TurboHeld() ? s_turbo_speed : 1;   /* level select: fast-forward */
        int shown = frame % turbo == 0;

        /* Audio: one field's worth, trimmed to hold the device queue. */
        if (astream || s_wav) {
            double want = audio_per_frame;
            if (astream) {
                int queued = SDL_GetAudioStreamQueued(astream) / 4;
                if (queued == 0 && frame > 10 && pace && turbo == 1) underruns++;
                double e = (double)(audio_target - queued) / audio_target;
                if (e > 1) e = 1;
                if (e < -1) e = -1;
                want *= 1.0 + 0.005 * e;
            }
            audio_acc += want;
            int n = (int)audio_acc;
            audio_acc -= n;
            while (n > 0) {
                int c = n > 4096 ? 4096 : n;
                RtlRenderAudio(abuf, c, 2);
                if (s_volume < 100)
                    for (int j = 0; j < c * 2; j++) abuf[j] = (int16_t)(abuf[j] * s_volume / 100);
                if (astream && pace && turbo == 1) SDL_PutAudioStreamData(astream, abuf, c * 4);
                if (s_wav && s_wav_frames < s_wav_limit) {
                    uint32_t w = (uint32_t)c;
                    if (w > s_wav_limit - s_wav_frames) w = s_wav_limit - s_wav_frames;
                    fwrite(abuf, 4, w, s_wav);
                    s_wav_frames += w;
                }
                n -= c;
            }
        }

        if (shown || (dump_window && frames > 0 && frame >= frames)) Present();
        if (dump_window && frames > 0 && frame >= frames) DumpWindow(dump_window);

        if (frames > 0 && frame >= frames) break;

        if (macro) deadline = SDL_GetTicksNS();
        else if (pace && !s_vsync && shown) {
            deadline += period_ns;
            uint64_t now = SDL_GetTicksNS();
            if (now < deadline) SDL_DelayPrecise(deadline - now);
            else if (now - deadline > 5 * period_ns) { deadline = now; late_resyncs++; }
        }
    }
    if (!g_fail) Autosave();
    RecStop("session ended");
    double wall = (double)(SDL_GetTicksNS() - t_start) / 1e9;

    printf("frames=%ld wall_s=%.3f fps=%.4f audio_underruns=%lu late_resyncs=%lu\n",
           frame, wall, wall > 0 ? (frame - frame_start) / wall : 0, underruns, late_resyncs);
    if (s_polled) printf("tape_words_used=%zu/%zu\n", s_poll_idx, s_tape_frames);
    if (s_rewind && getenv("TLK_REWIND_STATS"))
        printf("rewind_captures=%llu avg_us=%.1f entries=%d bytes=%zu\n", (unsigned long long)s_rw_captures,
               s_rw_captures ? (double)s_rw_ns / (double)s_rw_captures / 1000.0 : 0.0, tlk_rewind_count(s_rewind),
               tlk_rewind_bytes(s_rewind));
    printf("frame_sha256="); PrintHash(s_pixels, sizeof s_pixels);
    printf("\nwram_sha256="); PrintHash(g_ram, 0x20000); printf("\n");
    int rc = g_fail ? 6 : 0;
    if (dump_png) {
        if (WritePng(dump_png, s_pixels, kWidth, kHeight, kWidth * kBpp)) printf("dump_png=%s\n", dump_png);
        else rc = 7;
    }
    if (s_wav) {
        WavHeader(s_wav, s_audio_rate, s_wav_frames);
        fclose(s_wav);
        printf("wav=%s frames=%u rate=%d\n", wav_path, s_wav_frames, s_audio_rate);
    }
    if (astream) SDL_DestroyAudioStream(astream);
    if (s_pad) SDL_CloseGamepad(s_pad);
    if (s_haptic) SDL_CloseHaptic(s_haptic);
    TlkMenuImguiShutdown();
    recomp_runtime_ui_destroy(s_ui);
    if (tex) SDL_DestroyTexture(tex);
    if (s_scan_tex) SDL_DestroyTexture(s_scan_tex);
    TlkGpuShaderQuit();
    if (ren) SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    tlk_rewind_free(s_rewind);
    free(s_rw_buf);
    free(rom);
    free(s_tape);
    return rc;
}
