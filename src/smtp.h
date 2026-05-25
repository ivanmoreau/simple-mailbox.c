#pragma once

#include "context.h"
#include "mailbox.h"

#include <stdbool.h>

int sm_smtp_serve(sm_context* ctx);

bool sm_smtp_parse_recipient(
    const sm_configuration* configuration,
    const char* recipient,
    sm_mailbox_direction* out);
