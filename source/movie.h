#ifndef OPENVIII_MOVIE_H
#define OPENVIII_MOVIE_H

#include <citro3d.h>
#include <stdbool.h>
#include <stdio.h>

#include "zzz.h"

enum { MOVIE_WIDTH = 320, MOVIE_HEIGHT = 240 };

typedef struct Movie Movie;
typedef enum { MOVIE_PLAYING, MOVIE_FINISHED, MOVIE_ERROR } MovieStatus;

/* NDSP is initialized and owned by the caller. Channel 0 is reserved for
 * movies. Stop playback before NDSP teardown, then destroy this object. */
Movie *movie_create(bool ndsp_ready);
void movie_destroy(Movie *movie);

/* The caller owns file, and keeps it open through movie_stop. Call start and
 * update inside synchronized render frames. Start presents frame zero. The
 * next update starts the PCM clock without consuming any input itself. */
bool movie_start(Movie *movie, FILE *file, const ZzzEntry *range, C3D_Tex *texture);
MovieStatus movie_update(Movie *movie, C3D_Tex *texture);
void movie_stop(Movie *movie);

bool movie_has_audio(const Movie *movie);
const char *movie_error(const Movie *movie);

#endif
