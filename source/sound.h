#ifndef OPENVIII_SOUND_H
#define OPENVIII_SOUND_H

#include <3ds.h>

typedef struct {
    ndspWaveBuf wave;
    u32 rate;
    int channel;
} SoundTrack;

bool sound_load(SoundTrack *track, const char *path, int channel);
void sound_play(SoundTrack *track, float volume);
void sound_volume(const SoundTrack *track, float volume);
void sound_stop(const SoundTrack *track);
void sound_close(SoundTrack *track);

#endif
