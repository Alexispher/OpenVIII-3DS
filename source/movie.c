#include <3ds.h>
#include <stdlib.h>
#include <string.h>

#include "movie.h"
#include "pp_pack.h"

enum {
    DEFAULT_FPS = 24, MIN_FPS = 15, SAMPLE_RATE = 48000, BLOCK_FRAMES = 6,
    QUEUE_LEN = 4, BLOCK_BYTES = (SAMPLE_RATE / MIN_FPS) * BLOCK_FRAMES * 4,
    FRAME_BYTES = MOVIE_WIDTH * MOVIE_HEIGHT * sizeof(u16),
    MAX_FRAMES = 3509, MAX_RECORDS = 1 + MAX_FRAMES + (MAX_FRAMES + BLOCK_FRAMES - 1) / BLOCK_FRAMES,
    AUDIO_ID = 4096, MOVIE_CHANNEL = 0, DSP_STALL_SECONDS = 3,
};

typedef struct {
    ndspWaveBuf wave;
    u32 first_sample;
} AudioSlot;

struct Movie {
    PPPack pack;
    PPPackRecord records[MAX_RECORDS];
    u8 frame_data[FRAME_BYTES];
    u8 *pcm;
    AudioSlot slots[QUEUE_LEN];
    u32 frames, sample_frame, blocks, next_block;
    u32 shown, position;
    u64 start_tick, progress_tick;
    bool active, primed, frame_ready, submitted;
    const char *error;
};

static u32 read_u32(const u8 *bytes)
{
    return (u32)bytes[0] | ((u32)bytes[1] << 8) |
        ((u32)bytes[2] << 16) | ((u32)bytes[3] << 24);
}

static u32 block_samples(const Movie *movie, u32 block)
{
    const u32 remaining = movie->frames - block * BLOCK_FRAMES;
    return (remaining < BLOCK_FRAMES ? remaining : BLOCK_FRAMES) * movie->sample_frame;
}

static bool read_pack(Movie *movie, FILE *file, const ZzzEntry *range)
{
    if (!file || (range && !range->size) ||
        !pp_pack_open_indexed(&movie->pack, file, range ? range->offset : 0,
                              range ? range->size : 0, movie->records, MAX_RECORDS)) {
        return false;
    }
    const PPPackRecord *header = movie->records;
    u8 bytes[16];
    if (header->id != 1 || (header->size != 12 && header->size != 16) ||
        !pp_pack_read_entry(&movie->pack, header, bytes, sizeof(bytes))) {
        return false;
    }
    u32 fps;
    if (header->size == 12 && !memcmp(bytes, "PMEDIA01", 8)) {
        fps = DEFAULT_FPS;
    } else if (header->size == 16 && !memcmp(bytes, "PMEDIA02", 8)) {
        fps = read_u32(bytes + 12);
    } else {
        return false;
    }
    const u32 frames = read_u32(bytes + 8);
    if (fps < MIN_FPS || fps > 60 || SAMPLE_RATE % fps || !frames || frames > MAX_FRAMES) {
        return false;
    }
    const u32 blocks = (frames + BLOCK_FRAMES - 1) / BLOCK_FRAMES;
    if (movie->pack.count != 1 + frames + blocks) {
        return false;
    }

    movie->frames = frames;
    movie->blocks = blocks;
    movie->sample_frame = SAMPLE_RATE / fps;
    for (u32 i = 0; i < frames; ++i) {
        const PPPackRecord *record = &movie->records[1 + i];
        if (record->id != 2 + i || record->size != FRAME_BYTES) {
            return false;
        }
    }
    for (u32 i = 0; i < blocks; ++i) {
        const PPPackRecord *record = &movie->records[1 + frames + i];
        if (record->id != AUDIO_ID + i || record->size != block_samples(movie, i) * 4) {
            return false;
        }
    }
    return true;
}

static bool read_frame(Movie *movie, u32 index)
{
    return pp_pack_read_entry(&movie->pack, &movie->records[1 + index], movie->frame_data,
                              sizeof(movie->frame_data));
}

static bool suitable_texture(const C3D_Tex *texture)
{
    return texture && texture->data && texture->fmt == GPU_RGB565 &&
        texture->width >= MOVIE_WIDTH && texture->height >= MOVIE_HEIGHT &&
        texture->width % 8 == 0;
}

static void upload_frame(const Movie *movie, C3D_Tex *texture)
{
    const size_t row_bytes = MOVIE_WIDTH * 8 * sizeof(u16);
    const size_t texture_stride = texture->width * 8 * sizeof(u16);
    for (unsigned row = 0; row < MOVIE_HEIGHT / 8; ++row) {
        memcpy((u8 *)texture->data + row * texture_stride,
               movie->frame_data + row * row_bytes, row_bytes);
    }
    C3D_TexFlush(texture);
}

static bool read_audio_block(Movie *movie, u32 block)
{
    const unsigned index = block % QUEUE_LEN;
    AudioSlot *slot = &movie->slots[index];
    u8 *destination = movie->pcm + index * BLOCK_BYTES;
    const PPPackRecord *record = &movie->records[1 + movie->frames + block];
    if (!pp_pack_read_entry(&movie->pack, record, destination, BLOCK_BYTES) ||
        R_FAILED(DSP_FlushDataCache(destination, record->size))) {
        return false;
    }
    slot->first_sample = block * BLOCK_FRAMES * movie->sample_frame;
    slot->wave.data_vaddr = destination;
    slot->wave.nsamples = record->size / 4;
    return true;
}

static bool fill_audio(Movie *movie)
{
    while (movie->next_block < movie->blocks) {
        const u32 block = movie->next_block;
        ndspWaveBuf *wave = &movie->slots[block % QUEUE_LEN].wave;
        const u8 status = *(volatile u8 *)&wave->status;
        if (status != NDSP_WBUF_FREE && status != NDSP_WBUF_DONE) {
            break;
        }
        if (!read_audio_block(movie, block)) {
            return false;
        }
        ndspChnWaveBufAdd(MOVIE_CHANNEL, wave);
        ++movie->next_block;
    }
    return true;
}

static u32 pcm_position(const Movie *movie)
{
    const u16 before = ndspChnGetWaveBufSeq(MOVIE_CHANNEL);
    const u32 sample = ndspChnGetSamplePos(MOVIE_CHANNEL);
    const u16 after = ndspChnGetWaveBufSeq(MOVIE_CHANNEL);
    u32 position = movie->position;
    for (unsigned i = 0; i < QUEUE_LEN; ++i) {
        const AudioSlot *slot = &movie->slots[i];
        const ndspWaveBuf *wave = &slot->wave;
        const u8 status = *(const volatile u8 *)&wave->status;
        u32 samples;
        if (status == NDSP_WBUF_DONE) {
            samples = wave->nsamples;
        } else if (before != after || before == 0 || wave->sequence_id != before ||
                   status != NDSP_WBUF_PLAYING) {
            continue;
        } else {
            samples = sample < wave->nsamples ? sample : wave->nsamples;
        }
        const u32 end = slot->first_sample + samples;
        if (end > position) {
            position = end;
        }
    }
    return position;
}

Movie *movie_create(bool ndsp_ready)
{
    Movie *movie = calloc(1, sizeof(*movie));
    if (movie && ndsp_ready) {
        movie->pcm = linearAlloc(QUEUE_LEN * BLOCK_BYTES);
        if (!movie->pcm) {
            movie->error = "Could not allocate cinematic PCM buffers";
        }
    }
    return movie;
}

void movie_stop(Movie *movie)
{
    if (movie) {
        if (movie->submitted) {
            ndspChnWaveBufClear(MOVIE_CHANNEL);
            movie->submitted = false;
        }
        movie->active = false;
        movie->pack = (PPPack){0};
    }
}

void movie_destroy(Movie *movie)
{
    if (movie) {
        if (movie->pcm) {
            linearFree(movie->pcm);
        }
        free(movie);
    }
}

bool movie_has_audio(const Movie *movie)
{
    return movie && movie->pcm;
}

const char *movie_error(const Movie *movie)
{
    return movie ? movie->error : "Could not allocate the movie player";
}

bool movie_start(Movie *movie, FILE *file, const ZzzEntry *range, C3D_Tex *texture)
{
    if (!movie) {
        return false;
    }
    movie_stop(movie);
    movie->error = NULL;
    if (!suitable_texture(texture)) {
        movie->error = "Invalid cinematic texture";
        return false;
    }
    if (!read_pack(movie, file, range)) {
        movie->error = "Cinematic pack frame or PCM index is invalid";
        return false;
    }
    if (!read_frame(movie, 0)) {
        movie->error = "Could not read the first cinematic frame";
        return false;
    }
    upload_frame(movie, texture);

    movie->shown = 0;
    movie->position = 0;
    movie->next_block = 0;
    movie->frame_ready = false;
    movie->primed = false;
    if (movie->pcm) {
        ndspChnReset(MOVIE_CHANNEL);
        ndspChnSetInterp(MOVIE_CHANNEL, NDSP_INTERP_LINEAR);
        ndspChnSetRate(MOVIE_CHANNEL, SAMPLE_RATE);
        ndspChnSetFormat(MOVIE_CHANNEL, NDSP_FORMAT_STEREO_PCM16);
        float mix[12] = {1.0f, 1.0f};
        ndspChnSetMix(MOVIE_CHANNEL, mix);
        memset(movie->slots, 0, sizeof(movie->slots));
        const u32 prime = movie->blocks < QUEUE_LEN ? movie->blocks : QUEUE_LEN;
        while (movie->next_block < prime) {
            if (!read_audio_block(movie, movie->next_block)) {
                movie->error = "Could not prime cinematic PCM for NDSP";
                return false;
            }
            ++movie->next_block;
        }
    }
    movie->active = true;
    return true;
}

static MovieStatus fail(Movie *movie, const char *error)
{
    movie->error = error;
    movie_stop(movie);
    return MOVIE_ERROR;
}

MovieStatus movie_update(Movie *movie, C3D_Tex *texture)
{
    if (!movie || !movie->active) {
        return MOVIE_ERROR;
    }
    if (!suitable_texture(texture)) {
        return fail(movie, "Invalid cinematic texture");
    }
    const u64 now = svcGetSystemTick();
    if (!movie->primed) {
        movie->start_tick = now;
        movie->progress_tick = now;
        movie->primed = true;
        if (movie->pcm) {
            // Queue only after frame zero was presented. The DSP never sees a
            // paused first buffer or inherits input from the preceding screen.
            for (unsigned i = 0; i < movie->next_block; ++i) {
                ndspChnWaveBufAdd(MOVIE_CHANNEL, &movie->slots[i].wave);
            }
            movie->submitted = true;
        }
    }

    const u32 end = movie->frames * movie->sample_frame;
    if (movie->pcm) {
        const u32 position = pcm_position(movie);
        if (position > movie->position) {
            movie->progress_tick = now;
            movie->position = position;
        } else if (position < end && now - movie->progress_tick >= (u64)SYSCLOCK_ARM11 * DSP_STALL_SECONDS) {
            return fail(movie, "NDSP cinematic sample clock stopped");
        }
        // Count completion before reusing slots so a finished final buffer
        // advances the clock even when the DSP reports sequence zero.
        if (!fill_audio(movie)) {
            return fail(movie, "Could not stream cinematic PCM to NDSP");
        }
    } else {
        const u64 elapsed = now - movie->start_tick;
        const u64 duration_ticks = (u64)end * SYSCLOCK_ARM11 / SAMPLE_RATE;
        movie->position = elapsed >= duration_ticks ? end :
            (u32)(elapsed * SAMPLE_RATE / SYSCLOCK_ARM11);
    }

    if (movie->shown + 1 == movie->frames) {
        if (movie->position >= end) {
            movie_stop(movie);
            return MOVIE_FINISHED;
        }
        return MOVIE_PLAYING;
    }

    if (!movie->frame_ready) {
        if (!read_frame(movie, movie->shown + 1)) {
            return fail(movie, "Could not read a cinematic frame");
        }
        movie->frame_ready = true;
    }
    if (movie->position / movie->sample_frame > movie->shown) {
        // Present the next frame even after a slow read. Never jump over a
        // source image, and wait until the displayed last frame before return.
        upload_frame(movie, texture);
        movie->frame_ready = false;
        ++movie->shown;
    }
    return MOVIE_PLAYING;
}
