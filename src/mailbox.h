#pragma once

#include "configuration.h"

#include <stdbool.h>
#include <stddef.h>

#ifndef SM_PATH_MAX
#define SM_PATH_MAX 4096
#endif

typedef struct {
    char local[128];
    char sublocal[128];
    bool has_sublocal;
} sm_mailbox_direction;

bool sm_mailbox_parse_address(
    const sm_configuration* configuration,
    const char* address,
    sm_mailbox_direction* out);

bool sm_mailbox_build_dir(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    char* out,
    size_t out_size);

bool sm_mailbox_save_message(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* data,
    size_t size,
    size_t index);

bool sm_mailbox_message_paths(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* id,
    char* unread_path,
    size_t unread_path_size,
    char* read_path,
    size_t read_path_size);

bool sm_mailbox_message_id_from_filename(
    const char* filename,
    char* out,
    size_t out_size,
    bool* out_read);

