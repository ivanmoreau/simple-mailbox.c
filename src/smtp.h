#pragma once

#include "context.h"

#include <stdbool.h>

int sm_smtp_serve(sm_context* ctx);

typedef struct {
    char local[128];
    char sublocal[128];
    bool has_sublocal;
} sm_mailbox_direction;

bool sm_smtp_parse_recipient(
    const sm_configuration* configuration,
    const char* recipient,
    sm_mailbox_direction* out);
