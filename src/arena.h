#pragma once

#include <stddef.h>

typedef struct sm_arena sm_arena;

size_t sm_sizeof(size_t memory_size);

sm_arena* sm_init(void* buffer, size_t size);

void* sm_malloc(sm_arena* arena, size_t size);

void sm_free(sm_arena* arena, void* ptr);

size_t sm_arena_free_size(sm_arena* arena);
