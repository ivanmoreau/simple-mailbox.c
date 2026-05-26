#define BUDDY_ALLOC_IMPLEMENTATION

#include "arena.h"
#include "buddy_alloc.h"

size_t sm_sizeof(size_t memory_size)
{
    return buddy_sizeof(memory_size);
}

sm_arena* sm_init(void* buffer, size_t size)
{
    return (sm_arena*)buddy_embed(buffer, size);
}

void* sm_malloc(sm_arena* arena, size_t size)
{
    return buddy_malloc((struct buddy*)arena, size);
}

void sm_free(sm_arena* arena, void* ptr)
{
    buddy_free((struct buddy*)arena, ptr);
}

size_t sm_arena_free_size(sm_arena* arena)
{
    return buddy_arena_free_size((struct buddy*)arena);
}
