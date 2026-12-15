#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mod_codec_common.h"
#include "mod_effects_common.h"
#include "py/obj.h"

// Maximum number of effects that can be chained onto one pipeline.
#define AUDIO_PIPELINE_MAX_EFFECTS 8

extern const mp_obj_type_t audio_pipeline_type;
