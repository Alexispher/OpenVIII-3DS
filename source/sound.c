#include "sound.h"
#include "fs_archive.h"

#include <string.h>

bool sound_load(SoundTrack *track, const char *path, int channel)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    u8 header[20];
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "OVAUDIO1", 8)) {
        fclose(file);
        return false;
    }
    const u32 rate = fs_u32(header + 8), frames = fs_u32(header + 12), loop = fs_u32(header + 16);
    if (rate < 8000 || rate > 48000 || !frames || frames > 1024 * 1024 || (loop && loop != frames)) {
        fclose(file);
        return false;
    }
    const size_t bytes = (size_t)frames * 2 * sizeof(s16);
    s16 *pcm = linearAlloc(bytes);
    const bool ok = pcm && fread(pcm, 1, bytes, file) == bytes && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!ok) {
        if (pcm) {
            linearFree(pcm);
        }
        return false;
    }
    DSP_FlushDataCache(pcm, bytes);
    *track = (SoundTrack){
        .wave = {.data_pcm16 = pcm, .nsamples = frames, .looping = loop != 0},
        .channel = channel, .rate = rate,
    };
    return true;
}

void sound_volume(const SoundTrack *track, float volume)
{
    if (track->wave.data_pcm16) {
        float mix[12] = {volume, volume};
        ndspChnSetMix(track->channel, mix);
    }
}

void sound_play(SoundTrack *track, float volume)
{
    if (!track->wave.data_pcm16) {
        return;
    }
    ndspChnReset(track->channel);
    ndspChnSetInterp(track->channel, NDSP_INTERP_LINEAR);
    ndspChnSetRate(track->channel, track->rate);
    ndspChnSetFormat(track->channel, NDSP_FORMAT_STEREO_PCM16);
    sound_volume(track, volume);
    ndspChnWaveBufAdd(track->channel, &track->wave);
}

void sound_stop(const SoundTrack *track)
{
    if (track->wave.data_pcm16) {
        ndspChnWaveBufClear(track->channel);
    }
}

void sound_close(SoundTrack *track)
{
    if (track->wave.data_pcm16) {
        sound_stop(track);
        linearFree(track->wave.data_pcm16);
        *track = (SoundTrack){0};
    }
}
