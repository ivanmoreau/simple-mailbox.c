#pragma once

#include <stdbool.h>

typedef struct {
    const char* base_domain;
    const char* storage_path;
    const char* listen_host;
    unsigned short listen_port;
    const char* http_listen_host;
    unsigned short http_listen_port;
    const char* tls_certificate_path;
    const char* tls_private_key_path;
} sm_configuration;

struct sm_context;

void sm_configuration_defaults(sm_configuration* configuration);
bool sm_configuration_load(struct sm_context* ctx, const char* path, sm_configuration* configuration);
bool sm_configuration_has_tls(const sm_configuration* configuration);
