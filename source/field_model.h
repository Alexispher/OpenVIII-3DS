#ifndef FIELD_MODEL_H
#define FIELD_MODEL_H
#include "game.h"
typedef struct { unsigned models, meshes, vertices, faces, bones, missing; } FieldModelStats;
bool field_model_load(const Game *game, FieldModelStats *stats);
void field_model_preview(void);
#endif
