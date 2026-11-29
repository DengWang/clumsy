#pragma once

#include <stdio.h>
#include "filter_builder.h"

#define FILTER_PRESET_MAX 16
#define FILTER_PRESET_NAME_MAX 97

typedef struct {
    /* UTF-8 name; not a path. */
    char name[FILTER_PRESET_NAME_MAX];
    FilterBuilderInput draft;
} FilterTargetPreset;

typedef struct {
    int count;
    FilterTargetPreset items[FILTER_PRESET_MAX];
} FilterTargetPresets;

/* Format v1, binary and length-prefixed. Reading never mutates output on error.
 * These functions do not use DNS, WinDivert, or the current weak-network scenario. */
int filterPresetsRead(FILE *file, FilterTargetPresets *output);
int filterPresetsWrite(FILE *file, const FilterTargetPresets *presets);
int filterPresetsFind(const FilterTargetPresets *presets, const char *name);
int filterDraftEqual(const FilterBuilderInput *a, const FilterBuilderInput *b);

#ifdef _WIN32
/* Missing file means an empty store; bad data is an error, never a partial read.
 * Writes flush an exclusive temporary file and atomically replace the destination. */
int filterPresetsReadPath(const wchar_t *path, FilterTargetPresets *output);
int filterPresetsWritePath(const wchar_t *path, const FilterTargetPresets *presets);
#endif
