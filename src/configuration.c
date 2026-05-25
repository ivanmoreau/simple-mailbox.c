#include "configuration.h"

#include "context.h"
#include "json.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void* json_arena_alloc(void* user_data, size_t size)
{
    sm_context* ctx = user_data;
    return sm_malloc(ctx->arena, size);
}

static const struct json_value_s* object_get(const struct json_object_s* object, const char* name)
{
    for (struct json_object_element_s* element = object->start; element; element = element->next) {
        if (element->name->string_size == strlen(name) &&
            memcmp(element->name->string, name, element->name->string_size) == 0) {
            return element->value;
        }
    }

    return NULL;
}

static const struct json_string_s* optional_json_string(const struct json_object_s* object, const char* name)
{
    const struct json_value_s* value = object_get(object, name);
    if (!value || value->type != json_type_string) {
        return NULL;
    }

    return value->payload;
}

static const char* copy_json_string(sm_context* ctx, const struct json_string_s* string)
{
    char* result = sm_malloc(ctx->arena, string->string_size + 1);
    if (!result) {
        return NULL;
    }

    memcpy(result, string->string, string->string_size);
    result[string->string_size] = '\0';
    return result;
}

static bool optional_port(const struct json_object_s* object, const char* name, unsigned short* out)
{
    char buffer[32];
    char* end = NULL;
    unsigned long value;
    const struct json_number_s* number;
    const struct json_value_s* json_value = object_get(object, name);

    if (!json_value) {
        return true;
    }
    if (json_value->type != json_type_number) {
        return false;
    }

    number = json_value->payload;
    if (number->number_size >= sizeof(buffer)) {
        return false;
    }

    memcpy(buffer, number->number, number->number_size);
    buffer[number->number_size] = '\0';

    errno = 0;
    value = strtoul(buffer, &end, 10);
    if (errno || *end != '\0' || value == 0 || value > 65535) {
        return false;
    }

    *out = (unsigned short)value;
    return true;
}

void sm_configuration_defaults(sm_configuration* configuration)
{
    configuration->base_domain = "localhost";
    configuration->storage_path = "./inbox";
    configuration->listen_host = "0.0.0.0";
    configuration->listen_port = 2525;
    configuration->http_listen_host = "127.0.0.1";
    configuration->http_listen_port = 8080;
    configuration->tls_certificate_path = NULL;
    configuration->tls_private_key_path = NULL;
}

bool sm_configuration_load(sm_context* ctx, const char* path, sm_configuration* configuration)
{
    FILE* file;
    long length;
    char* data;
    struct json_parse_result_s result;
    struct json_value_s* root;
    const struct json_object_s* object;
    const struct json_string_s* string;
    const char* value;

    sm_configuration_defaults(configuration);
    if (!path) {
        return true;
    }

    file = fopen(path, "rb");
    if (!file) {
        perror(path);
        return false;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    length = ftell(file);
    if (length < 0) {
        fclose(file);
        return false;
    }
    rewind(file);

    data = sm_malloc(ctx->arena, (size_t)length + 1);
    if (!data) {
        fclose(file);
        return false;
    }

    if (fread(data, 1, (size_t)length, file) != (size_t)length) {
        fclose(file);
        return false;
    }
    data[length] = '\0';
    fclose(file);

    memset(&result, 0, sizeof(result));
    root = json_parse_ex(data, (size_t)length, 0, json_arena_alloc, ctx, &result);
    if (!root) {
        fprintf(stderr, "%s:%zu:%zu: invalid JSON\n", path, result.error_line_no, result.error_row_no);
        return false;
    }
    if (root->type != json_type_object) {
        fprintf(stderr, "%s: configuration root must be an object\n", path);
        return false;
    }

    object = root->payload;
    string = optional_json_string(object, "base_domain");
    if (string) {
        value = copy_json_string(ctx, string);
        if (!value) {
            return false;
        }
        configuration->base_domain = value;
    }

    string = optional_json_string(object, "storage_path");
    if (string) {
        value = copy_json_string(ctx, string);
        if (!value) {
            return false;
        }
        configuration->storage_path = value;
    }

    string = optional_json_string(object, "listen_host");
    if (string) {
        value = copy_json_string(ctx, string);
        if (!value) {
            return false;
        }
        configuration->listen_host = value;
    }

    if (!optional_port(object, "listen_port", &configuration->listen_port)) {
        fprintf(stderr, "%s: listen_port must be an integer from 1 to 65535\n", path);
        return false;
    }

    string = optional_json_string(object, "http_listen_host");
    if (string) {
        value = copy_json_string(ctx, string);
        if (!value) {
            return false;
        }
        configuration->http_listen_host = value;
    }

    if (!optional_port(object, "http_listen_port", &configuration->http_listen_port)) {
        fprintf(stderr, "%s: http_listen_port must be an integer from 1 to 65535\n", path);
        return false;
    }

    string = optional_json_string(object, "tls_certificate_path");
    if (string && string->string_size > 0) {
        value = copy_json_string(ctx, string);
        if (!value) {
            return false;
        }
        configuration->tls_certificate_path = value;
    }

    string = optional_json_string(object, "tls_private_key_path");
    if (string && string->string_size > 0) {
        value = copy_json_string(ctx, string);
        if (!value) {
            return false;
        }
        configuration->tls_private_key_path = value;
    }

    return true;
}

bool sm_configuration_has_tls(const sm_configuration* configuration)
{
    return configuration->tls_certificate_path && configuration->tls_private_key_path;
}
