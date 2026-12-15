#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>

#include "game.h"
#include "infirmary.h"
#include "field_model.h"
#include "movie.h"
#include "sound.h"

enum {
    WIDTH = MOVIE_WIDTH, HEIGHT = MOVIE_HEIGHT, TEXTURE_WIDTH = 512, TEXTURE_HEIGHT = 256,
    FRAME_BYTES = WIDTH * HEIGHT * sizeof(u16), ARCHIVE_COUNT = 2, CREDITS_PARTS = 3,
    LOGO_IN_MS = 1250, LOGO_OUT_AT_MS = 6020, LOGO_OUT_MS = 1050, LOGO_TOTAL_MS = 7100,
    LEGACY_IN_MS = 1500, LEGACY_OUT_AT_MS = 7100, LEGACY_OUT_MS = 4800,
    PRESS_FADE_MS = 1150, NEW_GAME_FADE_MS = 2000, FIELD_TICKS_PER_SECOND = 30,
};

#define RESOURCE_DIR "sdmc:/3ds/openviii/"

static const char *const archive_paths[ARCHIVE_COUNT] = {
    RESOURCE_DIR "other.zzz", RESOURCE_DIR "main.zzz",
};
static const char *const credits_paths[CREDITS_PARTS] = {
    "credits-01.ppk", "credits-02.ppk", "credits-03.ppk",
};
static u8 splash_data[4][FRAME_BYTES];
static u8 title_data[FRAME_BYTES];
static u16 field_pixels[FIELD_WIDTH * FIELD_HEIGHT];

static void upload_tiled(C3D_Tex *texture, const u8 *pixels)
{
    // One row of 8x8 tiles per copy. The pack omits the PICA texture padding.
    const size_t row_bytes = WIDTH * 8 * sizeof(u16);
    const size_t texture_stride = TEXTURE_WIDTH * 8 * sizeof(u16);
    for (unsigned row = 0; row < HEIGHT / 8; ++row) {
        memcpy((u8 *)texture->data + row * texture_stride,
               pixels + row * row_bytes, row_bytes);
    }
    C3D_TexFlush(texture);
}

static void upload_field(C3D_Tex *texture)
{
    u16 *dest = texture->data;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; ++x) {
            const unsigned morton = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) |
                ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
            const unsigned tile = (y / 8) * (TEXTURE_WIDTH / 8) + x / 8;
            dest[64 * tile + morton] = field_pixels[y * WIDTH + x];
        }
    }
    C3D_TexFlush(texture);
}

static void draw_label(C2D_TextBuf buffer, const char *label, float x, float y,
                       float scale, u32 color)
{
    C2D_Text text;
    C2D_TextParse(&text, buffer, label);
    C2D_TextOptimize(&text);
    C2D_DrawText(&text, C2D_WithColor, x, y, 0, scale, scale, color);
}

typedef enum { SQUARE_LOGO, DOTEMU_MOVIE, ACCESS_LOGO, PRESS_KEY, LEGACY_LOGO, TITLE, SAVE_PICKER,
               START_FIELD, INTRO_MOVIE, CREDITS_MOVIE, FIELD, DATA_ERROR } Screen;
typedef enum { NEW_GAME, CONTINUE, CREDITS, MENU_COUNT } Menu;

typedef struct {
    Screen screen;
    u64 since;
    FILE *movie_file;
    const char *movie_name;
    unsigned credits_part;
    bool movie_first, image_dirty, new_game_fade;
    bool entering_infirmary;
    InfirmaryEntry infirmary;
    const char *status;
    char status_buffer[96];
} App;

static void show_screen(App *app, Screen screen)
{
    app->screen = screen;
    app->since = osGetTime();
    app->image_dirty = true;
    app->new_game_fade = false;
    app->entering_infirmary = false;
}

static void error_file(App *app, const char *message, const char *name)
{
    snprintf(app->status_buffer, sizeof(app->status_buffer), "%s %s", message, name);
    app->status = app->status_buffer;
}

static bool read_image(const char *name, u8 out[FRAME_BYTES])
{
    char path[96];
    snprintf(path, sizeof(path), "%s%s", RESOURCE_DIR, name);
    FILE *file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    const bool ok = fread(out, 1, FRAME_BYTES, file) == FRAME_BYTES &&
        fgetc(file) == EOF && !ferror(file);
    fclose(file);
    return ok;
}

static void schedule_movie(App *app, Screen screen, const char *filename)
{
    show_screen(app, screen);
    app->movie_name = filename;
    app->movie_first = true;
}

static void end_movie(App *app, Movie *movie)
{
    movie_stop(movie);
    if (app->movie_file) {
        fclose(app->movie_file);
        app->movie_file = NULL;
    }
    app->movie_first = false;
}

static bool is_movie(Screen screen)
{
    return screen == DOTEMU_MOVIE || screen == INTRO_MOVIE || screen == CREDITS_MOVIE;
}

enum { CHECKPOINT_HEADER = 12, CHECKPOINT_SIZE = CHECKPOINT_HEADER + JSM_FIELD_VAR_BYTES + 3 };

static u32 checkpoint_hash(const u8 *bytes, size_t size)
{
    u32 hash = 2166136261u;
    while (size--) {
        hash = (hash ^ *bytes++) * 16777619u;
    }
    return hash;
}

static bool opening_checkpoint(JsmField *script, SavedField *save)
{
    FILE *file = fopen(RESOURCE_DIR "opening.sav", "rb");
    if (!file) {
        return false;
    }
    u8 data[CHECKPOINT_SIZE + 4];
    const bool ok = fread(data, 1, sizeof(data), file) == sizeof(data) &&
        fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!ok || memcmp(data, "OV8OPEN1", 8) ||
        checkpoint_hash(data, CHECKPOINT_SIZE) != fs_u32(data + CHECKPOINT_SIZE)) {
        return false;
    }
    if (save) {
        *save = (SavedField){.field = fs_u16(data + 8), .triangle = fs_u16(data + 10)};
        memcpy(script->variables, data + CHECKPOINT_HEADER, sizeof(script->variables));
        memcpy(script->party, data + CHECKPOINT_HEADER + sizeof(script->variables), sizeof(script->party));
    }
    return true;
}

static bool write_opening_checkpoint(const Game *game, const JsmField *script)
{
    if (opening_checkpoint(NULL, NULL)) {
        return true;
    }
    // Preserve an existing invalid file so it can be inspected or recovered.
    FILE *file = fopen(RESOURCE_DIR "opening.sav", "rb");
    if (file) {
        fclose(file);
        return false;
    }
    u8 data[CHECKPOINT_SIZE + 4] = "OV8OPEN1";
    data[8] = (u8)game->field_id;
    data[9] = (u8)(game->field_id >> 8);
    data[10] = (u8)game->triangle;
    data[11] = (u8)(game->triangle >> 8);
    memcpy(data + CHECKPOINT_HEADER, script->variables, sizeof(script->variables));
    memcpy(data + CHECKPOINT_HEADER + sizeof(script->variables), script->party, sizeof(script->party));
    const u32 hash = checkpoint_hash(data, CHECKPOINT_SIZE);
    for (unsigned i = 0; i < 4; ++i) {
        data[CHECKPOINT_SIZE + i] = (u8)(hash >> (i * 8));
    }

    file = fopen(RESOURCE_DIR "opening.tmp", "wb");
    if (!file) {
        return false;
    }
    const bool wrote = fwrite(data, 1, sizeof(data), file) == sizeof(data);
    const bool closed = fclose(file) == 0;
    if (wrote && closed && rename(RESOURCE_DIR "opening.tmp", RESOURCE_DIR "opening.sav") == 0) {
        return true;
    }
    remove(RESOURCE_DIR "opening.tmp");
    return false;
}

static bool resume_field(App *app, Game *game, const SavedField *save)
{
    if (!game_field(game, save->field, save->triangle, field_pixels)) {
        app->status = "Could not load the saved field";
        return false;
    }
    game->x = save->x;
    game->y = save->y;
    game->direction = save->direction;
    show_screen(app, FIELD);
    app->status = NULL;
    return true;
}

static void begin_infirmary(App *app, const Game *game, const JsmField *script, SoundTrack *music)
{
    if (game->field_id != 180) {
        return;
    }
    const JsmResult result = infirmary_entry(game, script, &app->infirmary);
    if (result != JSM_OK || app->infirmary.music_id != 38) {
        app->status = "Could not initialize the infirmary entry script";
        return;
    }
    app->entering_infirmary = true;
    app->since = osGetTime();
    sound_play(music, app->infirmary.music_initial / 127.0f);
}

static void run_startup_script(App *app, Game *game, JsmField *script, SoundTrack *music)
{
    JsmFieldEvent event;
    const JsmResult result = jsm_field_run(script, &event);
    if (result != JSM_OK) {
        if (result == JSM_UNSUPPORTED) {
            snprintf(app->status_buffer, sizeof(app->status_buffer),
                     "Startup JSM opcode %u is unsupported", script->unsupported_opcode);
            app->status = app->status_buffer;
        } else {
            app->status = result == JSM_BUDGET_EXHAUSTED ?
                "Startup JSM exceeded its step limit" : "Invalid startup JSM";
        }
        show_screen(app, TITLE);
    } else if (event.type == JSM_FIELD_MOVIE && event.id == 30) {
        schedule_movie(app, INTRO_MOVIE, "intro.ppk");
    } else if (event.type == JSM_FIELD_MAP_JUMP) {
        const SavedField destination = {.field = event.id, .triangle = event.triangle};
        if (!resume_field(app, game, &destination)) {
            show_screen(app, TITLE);
        } else {
            begin_infirmary(app, game, script, music);
            if (!write_opening_checkpoint(game, script)) {
                app->status = "Could not write the opening checkpoint";
            }
        }
    } else {
        app->status = "Unexpected event in the startup script";
        show_screen(app, TITLE);
    }
}

static void init_game(App *app, Game *game, ZzzArchive archives[ARCHIVE_COUNT])
{
    for (unsigned i = 0; i < ARCHIVE_COUNT; ++i) {
        FILE *file = fopen(archive_paths[i], "rb");
        if (!file || !zzz_open(&archives[i], file)) {
            if (file) {
                fclose(file);
            }
            error_file(app, file ? "Invalid" : "Missing", i ? "main.zzz" : "other.zzz");
            return;
        }
    }
    if (!game_init(game, &archives[1])) {
        app->status = "Could not initialize field data or init.out";
    } else if (!read_image("square.rgb565", splash_data[0])) {
        app->status = "Missing or invalid Square Enix image";
    } else if (!read_image("access.rgb565", splash_data[1])) {
        app->status = "Missing or invalid Access Games image";
    } else if (!read_image("press.rgb565", splash_data[2])) {
        app->status = "Missing or invalid Remastered title prompt";
    } else if (!read_image("squaresoft.rgb565", splash_data[3])) {
        app->status = "Missing or invalid Squaresoft image";
    } else if (!read_image("title-remastered.rgb565", title_data)) {
        app->status = "Missing or invalid title image";
    } else {
        show_screen(app, SQUARE_LOGO);
    }
}

static float fraction(u64 elapsed, u64 duration)
{
    return !duration || elapsed >= duration ? 1.0f : (float)elapsed / (float)duration;
}

static u8 logo_darkness(u64 elapsed, u64 fade_in, u64 fade_out_at, u64 fade_out)
{
    if (elapsed < fade_in) {
        return (u8)(255 * (1.0f - fraction(elapsed, fade_in)));
    }
    return elapsed < fade_out_at ? 0 : (u8)(255 * fraction(elapsed - fade_out_at, fade_out));
}

static void update_movie(App *app, Movie *movie, C3D_Tex *texture, bool skip)
{
    if (app->movie_first) {
        app->movie_first = false;
        char path[96];
        snprintf(path, sizeof(path), "%s%s", RESOURCE_DIR, app->movie_name);
        app->movie_file = fopen(path, "rb");
        if (!app->movie_file) {
            error_file(app, "Missing", app->movie_name);
            show_screen(app, app->screen == DOTEMU_MOVIE ? DATA_ERROR : TITLE);
        } else if (!movie_start(movie, app->movie_file, NULL, texture)) {
            error_file(app, movie_error(movie), app->movie_name);
            end_movie(app, movie);
            show_screen(app, app->screen == DOTEMU_MOVIE ? DATA_ERROR : TITLE);
        }
        return;
    }

    const MovieStatus status = skip ? MOVIE_FINISHED : movie_update(movie, texture);
    if (status == MOVIE_PLAYING) {
        return;
    }
    if (status == MOVIE_ERROR) {
        error_file(app, movie_error(movie), app->movie_name);
        end_movie(app, movie);
        show_screen(app, app->screen == DOTEMU_MOVIE ? DATA_ERROR : TITLE);
        return;
    }
    end_movie(app, movie);
    switch (app->screen) {
    case DOTEMU_MOVIE:
        show_screen(app, ACCESS_LOGO);
        break;
    case INTRO_MOVIE:
        show_screen(app, START_FIELD);
        break;
    case CREDITS_MOVIE:
        if (!skip && ++app->credits_part < CREDITS_PARTS) {
            schedule_movie(app, CREDITS_MOVIE, credits_paths[app->credits_part]);
        } else {
            show_screen(app, TITLE);
        }
        break;
    default:
        break;
    }
}

static void draw_menu(C2D_SpriteSheet sheet, Menu selection)
{
    for (unsigned i = 0; i < MENU_COUNT; ++i) {
        const C2D_Image text = C2D_SpriteSheetGetImage(sheet, i);
        C2D_DrawImageAt(text, 173, 170 + i * 19, 0, NULL, 0.60f, 0.60f);
    }
    const C2D_Image cursor = C2D_SpriteSheetGetImage(sheet, MENU_COUNT);
    C2D_DrawImageAt(cursor, 143, 170 + selection * 19, 0, NULL, 0.56f, 0.56f);
}

static void draw_field_fade(const InfirmaryEntry *entry, u64 elapsed)
{
    const float mix = fraction(elapsed, (u64)entry->palette_fade_ticks * 1000 / FIELD_TICKS_PER_SECOND);
    if (mix >= 1.0f) {
        return;
    }
    u8 rgb[3];
    for (unsigned i = 0; i < 3; ++i) {
        rgb[i] = (u8)(entry->palette_from[i] * (1.0f - mix) + entry->palette_to[i] * mix);
    }
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ONE, GPU_ZERO);
    C2D_DrawRectSolid(40, 0, 0, WIDTH, HEIGHT, C2D_Color32(rgb[0], rgb[1], rgb[2], 255));
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
}

static void draw_save_picker(C2D_TextBuf textbuf, unsigned slot, unsigned index,
                             const bool slots[GAME_SAVE_SLOTS][GAME_SAVES_PER_SLOT],
                             u32 white, u32 highlight)
{
    char label[40];
    snprintf(label, sizeof(label), "Load Game  /  Slot %u", slot + 1);
    draw_label(textbuf, label, 76, 39, 0.72f, white);
    const unsigned start = index / 5 * 5;
    for (unsigned row = 0; row < 5; ++row) {
        const unsigned entry = start + row;
        snprintf(label, sizeof(label), "%02u  %s", entry + 1,
                 slots[slot][entry] ? "Saved game" : "Empty");
        draw_label(textbuf, label, 84, 77 + 24 * row, 0.58f, entry == index ? highlight : white);
    }
}

int main(void)
{
    gfxInitDefault();
    osSetSpeedupEnable(true);
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        gfxExit();
        return 1;
    }
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        C3D_Fini();
        gfxExit();
        return 1;
    }
    C2D_Prepare();

    C3D_RenderTarget *top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    if (!top || !bottom) {
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        return 1;
    }
    C3D_Tex texture;
    const bool have_texture = C3D_TexInit(&texture, TEXTURE_WIDTH, TEXTURE_HEIGHT, GPU_RGB565);
    const Tex3DS_SubTexture region = {
        .width = WIDTH, .height = HEIGHT, .left = 0.0f, .top = 1.0f,
        .right = (float)WIDTH / TEXTURE_WIDTH, .bottom = 1.0f - (float)HEIGHT / TEXTURE_HEIGHT,
    };
    const C2D_Image image = {&texture, &region};
    if (have_texture) {
        C3D_TexSetFilter(&texture, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&texture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    }

    static Game game;
    static JsmField script;
    ZzzArchive archives[ARCHIVE_COUNT] = {0};
    App app = {.screen = DATA_ERROR};
    if (have_texture) {
        init_game(&app, &game, archives);
    } else {
        app.status = "Could not allocate the graphics texture";
    }

    C2D_SpriteSheet menu_sheet = C2D_SpriteSheetLoad(RESOURCE_DIR "title-ui.t3x");
    if (app.screen != DATA_ERROR && (!menu_sheet || C2D_SpriteSheetCount(menu_sheet) != MENU_COUNT + 1)) {
        show_screen(&app, DATA_ERROR);
        app.status = "Missing or invalid title-ui.t3x";
    }

    const Result dsp_result = ndspInit();
    const bool dsp_ready = R_SUCCEEDED(dsp_result);
    Movie *movie = movie_create(dsp_ready);
    SoundTrack move = {0}, confirm = {0}, music = {0};
    char audio_status[80] = "";
    if (!dsp_ready) {
        const Result missing = MAKERESULT(RL_PERMANENT, RS_NOTFOUND, RM_DSP, RD_NOT_FOUND);
        if (dsp_result == missing) {
            snprintf(audio_status, sizeof(audio_status), "NDSP firmware missing at /3ds/dspfirm.cdc");
        } else {
            snprintf(audio_status, sizeof(audio_status), "NDSP init failed (%08lX)", (unsigned long)(u32)dsp_result);
        }
    } else {
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        if (movie && !movie_has_audio(movie)) {
            snprintf(audio_status, sizeof(audio_status), "%s", movie_error(movie));
        }
        const bool move_ok = sound_load(&move, RESOURCE_DIR "menu-move.pcm", 1);
        const bool confirm_ok = sound_load(&confirm, RESOURCE_DIR "menu-confirm.pcm", 2);
        const bool music_ok = sound_load(&music, RESOURCE_DIR "infirmary.pcm", 3);
        if ((!move_ok || !confirm_ok || !music_ok) && !*audio_status) {
            snprintf(audio_status, sizeof(audio_status), "Missing or invalid %s",
                     !move_ok ? "menu-move.pcm" : !confirm_ok ? "menu-confirm.pcm" : "infirmary.pcm");
        }
    }
    if (!movie && app.screen != DATA_ERROR) {
        show_screen(&app, DATA_ERROR);
        app.status = "Could not allocate cinematic buffers";
    }

    bool slots[GAME_SAVE_SLOTS][GAME_SAVES_PER_SLOT] = {{false}};
    Menu selection = NEW_GAME;
    unsigned slot = 0, save_index = 0;
    const u32 black = C2D_Color32(0, 0, 0, 255);
    const u32 white = C2D_Color32(238, 241, 245, 255);
    const u32 highlight = C2D_Color32(242, 204, 138, 255);
    C2D_TextBuf textbuf = C2D_TextBufNew(512);

    while (aptMainLoop()) {
        hidScanInput();
        const u32 keys = hidKeysDown();
        if ((keys & KEY_START) && app.screen != PRESS_KEY && app.screen != LEGACY_LOGO) {
            break;
        }
        const u64 elapsed = osGetTime() - app.since;
        // Resolve input against the screen that owned it on this iteration.
        const Screen input_screen = app.screen;
        switch (input_screen) {
        case SQUARE_LOGO:
            if (elapsed >= LOGO_TOTAL_MS) {
                schedule_movie(&app, DOTEMU_MOVIE, "opening.ppk");
            }
            break;
        case ACCESS_LOGO:
            if (elapsed >= LOGO_TOTAL_MS) {
                show_screen(&app, PRESS_KEY);
            }
            break;
        case PRESS_KEY:
            if (keys & (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_START | KEY_SELECT)) {
                sound_play(&move, 1.0f);
                show_screen(&app, LEGACY_LOGO);
            }
            break;
        case LEGACY_LOGO:
            if (elapsed >= LEGACY_OUT_AT_MS + LEGACY_OUT_MS || (keys & (KEY_A | KEY_B | KEY_START))) {
                show_screen(&app, TITLE);
            }
            break;
        case TITLE:
            if (app.new_game_fade) {
                if (elapsed >= NEW_GAME_FADE_MS) {
                    if (!game_field(&game, GAME_START_FIELD, 0, field_pixels)) {
                        app.status = "Could not load the startup field";
                        show_screen(&app, TITLE);
                    } else if (jsm_field_start(&script, game.script.data, game.script.size) != JSM_OK) {
                        app.status = "Could not initialize the startup JSM";
                        show_screen(&app, TITLE);
                    } else {
                        run_startup_script(&app, &game, &script, &music);
                    }
                }
                break;
            }
            if (keys & (KEY_UP | KEY_DOWN)) {
                selection = (selection + ((keys & KEY_UP) ? MENU_COUNT - 1 : 1)) % MENU_COUNT;
                sound_play(&move, 1.0f);
                app.status = NULL;
            }
            if ((keys & KEY_A) && selection == NEW_GAME) {
                app.status = NULL;
                sound_play(&confirm, 1.0f);
                app.since = osGetTime();
                app.new_game_fade = true;
            } else if ((keys & KEY_A) && selection == CREDITS) {
                sound_play(&move, 1.0f);
                app.status = NULL;
                app.credits_part = 0;
                schedule_movie(&app, CREDITS_MOVIE, credits_paths[0]);
            } else if (((keys & KEY_A) && selection == CONTINUE) || (keys & KEY_Y)) {
                SavedField checkpoint;
                sound_play(&move, 1.0f);
                app.status = NULL;
                if ((keys & KEY_Y) || !opening_checkpoint(&script, &checkpoint)) {
                    game_scan_saves(RESOURCE_DIR, slots);
                    show_screen(&app, SAVE_PICKER);
                } else if (resume_field(&app, &game, &checkpoint)) {
                    begin_infirmary(&app, &game, &script, &music);
                }
            }
            break;
        case SAVE_PICKER:
            if (keys & KEY_B) {
                sound_play(&move, 1.0f);
                app.status = NULL;
                show_screen(&app, TITLE);
                break;
            }
            if (keys & (KEY_LEFT | KEY_RIGHT)) {
                slot ^= 1;
                app.status = NULL;
            }
            if (keys & (KEY_UP | KEY_DOWN)) {
                save_index = (save_index + ((keys & KEY_UP) ? GAME_SAVES_PER_SLOT - 1 : 1)) %
                    GAME_SAVES_PER_SLOT;
                app.status = NULL;
            }
            if (keys & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_A)) {
                sound_play(&move, 1.0f);
            }
            if (keys & KEY_A) {
                SavedField save;
                switch (game_read_save(RESOURCE_DIR, slot, save_index, &save)) {
                case SAVE_OK: resume_field(&app, &game, &save); break;
                case SAVE_MISSING: app.status = "No imported save in this slot"; break;
                case SAVE_INVALID: app.status = "Invalid PC field save"; break;
                case SAVE_UNSUPPORTED: app.status = "Only field saves are supported"; break;
                }
            }
            break;
        case START_FIELD:
            run_startup_script(&app, &game, &script, &music);
            break;
        case FIELD:
            if (keys & KEY_B) {
                sound_stop(&music);
                app.status = NULL;
                show_screen(&app, TITLE);
            } else if (app.entering_infirmary) {
                const u64 music_ms = (u64)app.infirmary.music_fade_ticks * 1000 / FIELD_TICKS_PER_SECOND;
                const float gain = fraction(elapsed, music_ms);
                const int delta = (int)app.infirmary.music_target - app.infirmary.music_initial;
                sound_volume(&music, (app.infirmary.music_initial + gain * delta) / 127.0f);
                const u64 entry_ticks = app.infirmary.palette_fade_ticks + app.infirmary.pause_ticks;
                if (elapsed >= entry_ticks * 1000 / FIELD_TICKS_PER_SECOND && !app.status) {
                    FieldModelStats stats;
                    if (field_model_load(&game, &stats)) {
                        snprintf(app.status_buffer, sizeof(app.status_buffer),
                            "ONE %u MCH %u V %u F %u B %u missing %u",
                            stats.models, stats.meshes, stats.vertices, stats.faces, stats.bones, stats.missing);
                        app.status = app.status_buffer;
                    } else {
                        snprintf(app.status_buffer, sizeof(app.status_buffer), "ONE error %u count %u", stats.missing, stats.models);
                        app.status = app.status_buffer;
                    }
                }
            }
            break;
        default:
            break;
        }

        if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) {
            continue;
        }
        if (is_movie(app.screen)) {
            const bool skip = input_screen == app.screen && (keys & KEY_B);
            update_movie(&app, movie, &texture, skip);
            // The next credits segment starts on the boundary of the prior segment.
            if (app.screen == CREDITS_MOVIE && app.movie_first) {
                update_movie(&app, movie, &texture, false);
            }
        }
        if (app.screen == START_FIELD) {
            run_startup_script(&app, &game, &script, &music);
        }
        if (app.image_dirty) {
            if (app.screen == TITLE) {
                upload_tiled(&texture, title_data);
            } else if (app.screen == FIELD) {
                upload_field(&texture);
            } else if (app.screen == SQUARE_LOGO || app.screen == ACCESS_LOGO) {
                upload_tiled(&texture, splash_data[app.screen == ACCESS_LOGO]);
            } else if (app.screen == PRESS_KEY || app.screen == LEGACY_LOGO) {
                upload_tiled(&texture, splash_data[app.screen == PRESS_KEY ? 2 : 3]);
            }
            app.image_dirty = false;
        }

        if (textbuf) {
            C2D_TextBufClear(textbuf);
        }
        C2D_TargetClear(top, black);
        C2D_SceneBegin(top);
        if (app.screen == TITLE || app.screen == FIELD || app.screen == SQUARE_LOGO ||
            app.screen == ACCESS_LOGO || app.screen == PRESS_KEY || app.screen == LEGACY_LOGO ||
            (is_movie(app.screen) && app.movie_file)) {
            const float scale = app.screen == INTRO_MOVIE ? 240.0f / 224.0f : 1.0f;
            C2D_DrawImageAt(image, (400 - WIDTH * scale) / 2, (240 - HEIGHT * scale) / 2,
                            0, NULL, scale, scale);
        }
        if (app.screen == TITLE) {
            draw_menu(menu_sheet, selection);
        } else if (textbuf && app.screen == SAVE_PICKER) {
            draw_save_picker(textbuf, slot, save_index, slots, white, highlight);
        }

        const u64 drawn_elapsed = osGetTime() - app.since;
        if (app.screen == SQUARE_LOGO || app.screen == ACCESS_LOGO || app.screen == PRESS_KEY ||
            app.screen == LEGACY_LOGO || app.new_game_fade) {
            u8 opacity;
            if (app.new_game_fade) {
                opacity = (u8)(255 * fraction(drawn_elapsed, NEW_GAME_FADE_MS));
            } else if (app.screen == LEGACY_LOGO) {
                opacity = logo_darkness(drawn_elapsed, LEGACY_IN_MS, LEGACY_OUT_AT_MS, LEGACY_OUT_MS);
            } else if (app.screen == PRESS_KEY) {
                opacity = (u8)(255 * (1.0f - fraction(drawn_elapsed, PRESS_FADE_MS)));
            } else {
                opacity = logo_darkness(drawn_elapsed, LOGO_IN_MS, LOGO_OUT_AT_MS, LOGO_OUT_MS);
            }
            if (opacity) {
                C2D_DrawRectSolid(0, 0, 0, 400, 240, C2D_Color32(0, 0, 0, opacity));
            }
        } else if (app.screen == FIELD && app.entering_infirmary) {
            draw_field_fade(&app.infirmary, drawn_elapsed);
            if (app.status == app.status_buffer) field_model_preview();
        }

        C2D_TargetClear(bottom, black);
        C2D_SceneBegin(bottom);
        if (textbuf) {
            if (app.status) {
                draw_label(textbuf, app.status, 10, 78, 0.47f, white);
            }
            if (app.screen == SAVE_PICKER) {
                draw_label(textbuf, "PC saves go in /3ds/openviii/saves", 14, 116, 0.50f, white);
                draw_label(textbuf, "Left/Right  Slot      A  Load      B  Back", 14, 158, 0.50f, white);
            }
            if (*audio_status) {
                draw_label(textbuf, audio_status, 10, 192, 0.47f, white);
            }
        }
        C3D_FrameEnd(0);
    }

    C3D_FrameSync();
    if (textbuf) {
        C2D_TextBufDelete(textbuf);
    }
    if (menu_sheet) {
        C2D_SpriteSheetFree(menu_sheet);
    }
    end_movie(&app, movie);
    sound_close(&move);
    sound_close(&confirm);
    sound_close(&music);
    if (dsp_ready) {
        ndspExit();
    }
    movie_destroy(movie);
    if (have_texture) {
        C3D_TexDelete(&texture);
    }
    game_close(&game);
    for (unsigned i = 0; i < ARCHIVE_COUNT; ++i) {
        if (archives[i].file) {
            fclose(archives[i].file);
        }
    }
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
