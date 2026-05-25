#pragma once

#include "arena.h"
#include "configuration.h"

#define SM_ARENA_BYTES (32u * 1024u * 1024u)

typedef struct sm_context {
    sm_arena* arena;
    sm_configuration configuration;
} sm_context;
