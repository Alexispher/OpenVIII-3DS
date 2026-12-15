#ifndef OPENVIII_FIELD_IMAGE_H
#define OPENVIII_FIELD_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { FIELD_WIDTH = 320, FIELD_HEIGHT = 240 };

/* Compose the default layers of a field in row-major RGB565. */
bool field_render(const uint8_t *mim, size_t mim_size,
                  const uint8_t *map, size_t map_size,
                  uint16_t pixels[FIELD_WIDTH * FIELD_HEIGHT]);

#endif
