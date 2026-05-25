#include "mailbox.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static bool is_safe_mailbox_char(char c)
{
    unsigned char u = (unsigned char)c;
    return isalnum(u) || c == '.' || c == '_' || c == '-';
}

static bool copy_lower_safe(char* dst, size_t dst_size, const char* src, size_t src_size)
{
    size_t i;

    if (src_size == 0 || src_size >= dst_size) {
        return false;
    }

    for (i = 0; i < src_size; i++) {
        if (!is_safe_mailbox_char(src[i])) {
            return false;
        }
        dst[i] = (char)tolower((unsigned char)src[i]);
    }
    dst[i] = '\0';

    return true;
}

static bool mkdir_recursive(const char* path)
{
    char tmp[SM_PATH_MAX];
    size_t len;

    len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) {
        return false;
    }

    memcpy(tmp, path, len + 1);
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }

    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return false;
    }

    return true;
}

bool sm_mailbox_parse_address(
    const sm_configuration* configuration,
    const char* address,
    sm_mailbox_direction* out)
{
    const char* at;
    const char* plus;
    const char* domain_end;
    size_t domain_len;
    size_t local_len;
    size_t sublocal_len;

    memset(out, 0, sizeof(*out));

    if (*address == '<') {
        address++;
    }

    at = strrchr(address, '@');
    if (!at || at == address) {
        return false;
    }

    domain_end = at + 1;
    while (*domain_end && !isspace((unsigned char)*domain_end) && *domain_end != '>') {
        domain_end++;
    }
    domain_len = (size_t)(domain_end - (at + 1));
    if (domain_len != strlen(configuration->base_domain) ||
        strncasecmp(at + 1, configuration->base_domain, domain_len) != 0) {
        return false;
    }

    plus = memchr(address, '+', (size_t)(at - address));
    if (plus) {
        local_len = (size_t)(plus - address);
        sublocal_len = (size_t)(at - plus - 1);
    } else {
        local_len = (size_t)(at - address);
        sublocal_len = 0;
    }

    if (!copy_lower_safe(out->local, sizeof(out->local), address, local_len)) {
        return false;
    }

    out->has_sublocal = false;
    out->sublocal[0] = '\0';
    if (plus) {
        if (!copy_lower_safe(out->sublocal, sizeof(out->sublocal), plus + 1, sublocal_len)) {
            return false;
        }
        out->has_sublocal = true;
    }

    return true;
}

bool sm_mailbox_build_dir(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    char* out,
    size_t out_size)
{
    int written;

    if (direction->has_sublocal) {
        written = snprintf(out, out_size, "%s/%s/%s",
            configuration->storage_path, direction->local, direction->sublocal);
    } else {
        written = snprintf(out, out_size, "%s/%s", configuration->storage_path, direction->local);
    }

    return written > 0 && (size_t)written < out_size;
}

bool sm_mailbox_save_message(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* data,
    size_t size,
    size_t index)
{
    char dir[SM_PATH_MAX];
    char path[SM_PATH_MAX];
    FILE* file;
    struct timespec ts;
    int written;

    if (!sm_mailbox_build_dir(configuration, direction, dir, sizeof(dir))) {
        return false;
    }
    if (!mkdir_recursive(dir)) {
        return false;
    }

    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return false;
    }

    written = snprintf(path, sizeof(path), "%s/%lld.%09ld.%ld.%zu.eml",
        dir, (long long)ts.tv_sec, ts.tv_nsec, (long)getpid(), index);
    if (written <= 0 || (size_t)written >= sizeof(path)) {
        return false;
    }

    file = fopen(path, "wb");
    if (!file) {
        return false;
    }
    if (fwrite(data, 1, size, file) != size) {
        fclose(file);
        return false;
    }

    return fclose(file) == 0;
}

bool sm_mailbox_message_paths(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* id,
    char* unread_path,
    size_t unread_path_size,
    char* read_path,
    size_t read_path_size)
{
    char dir[SM_PATH_MAX];
    int written;

    for (const char* p = id; *p; p++) {
        if (!is_safe_mailbox_char(*p)) {
            return false;
        }
    }

    if (!sm_mailbox_build_dir(configuration, direction, dir, sizeof(dir))) {
        return false;
    }

    written = snprintf(unread_path, unread_path_size, "%s/%s.eml", dir, id);
    if (written <= 0 || (size_t)written >= unread_path_size) {
        return false;
    }
    written = snprintf(read_path, read_path_size, "%s/%s.read.eml", dir, id);
    if (written <= 0 || (size_t)written >= read_path_size) {
        return false;
    }

    return true;
}

bool sm_mailbox_message_id_from_filename(
    const char* filename,
    char* out,
    size_t out_size,
    bool* out_read)
{
    size_t len = strlen(filename);
    size_t id_len;
    bool read = false;

    if (len > 9 && strcmp(filename + len - 9, ".read.eml") == 0) {
        read = true;
        id_len = len - 9;
    } else if (len > 4 && strcmp(filename + len - 4, ".eml") == 0) {
        id_len = len - 4;
    } else {
        return false;
    }

    if (id_len == 0 || id_len >= out_size) {
        return false;
    }
    for (size_t i = 0; i < id_len; i++) {
        if (!is_safe_mailbox_char(filename[i])) {
            return false;
        }
    }

    memcpy(out, filename, id_len);
    out[id_len] = '\0';
    if (out_read) {
        *out_read = read;
    }
    return true;
}

