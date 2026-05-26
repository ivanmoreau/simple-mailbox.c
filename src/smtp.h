#pragma once

#include "context.h"
#include "mailbox.h"

#include <stdbool.h>

int sm_smtp_serve(sm_context* ctx);

int sm_smtp_handle_session(sm_context* ctx, int fd);

bool sm_smtp_parse_recipient(
    const sm_configuration* configuration,
    const char* recipient,
    sm_mailbox_direction* out);
