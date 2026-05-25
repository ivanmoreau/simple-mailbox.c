#include "http.h"

#include "mailbox.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define SM_HTTP_REQUEST_MAX 8192
#define SM_HTTP_LIMIT_MAX 1000

typedef struct {
    char id[256];
    bool read;
    off_t size;
} sm_http_message;

static bool starts_with(const char* value, const char* prefix)
{
    return strncmp(value, prefix, strlen(prefix)) == 0;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool url_decode(char* dst, size_t dst_size, const char* src, size_t src_size)
{
    size_t used = 0;

    for (size_t i = 0; i < src_size; i++) {
        char c = src[i];
        if (used + 1 >= dst_size) {
            return false;
        }
        if (c == '%') {
            int hi;
            int lo;
            if (i + 2 >= src_size) {
                return false;
            }
            hi = hex_value(src[i + 1]);
            lo = hex_value(src[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            dst[used++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            dst[used++] = c;
        }
    }

    dst[used] = '\0';
    return true;
}

static int parse_uint_query(const char* query, const char* key, int fallback, int min, int max)
{
    size_t key_len = strlen(key);
    const char* p = query;

    while (p && *p) {
        const char* next = strchr(p, '&');
        size_t item_len = next ? (size_t)(next - p) : strlen(p);

        if (item_len > key_len + 1 &&
            memcmp(p, key, key_len) == 0 &&
            p[key_len] == '=') {
            char buffer[32];
            char* end = NULL;
            long value;
            size_t value_len = item_len - key_len - 1;

            if (value_len >= sizeof(buffer)) {
                return fallback;
            }
            memcpy(buffer, p + key_len + 1, value_len);
            buffer[value_len] = '\0';
            value = strtol(buffer, &end, 10);
            if (*end != '\0') {
                return fallback;
            }
            if (value < min) {
                return min;
            }
            if (value > max) {
                return max;
            }
            return (int)value;
        }

        p = next ? next + 1 : NULL;
    }

    return fallback;
}

static int write_all(int fd, const char* data, size_t size)
{
    while (size > 0) {
        ssize_t written = send(fd, data, size, 0);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        data += written;
        size -= (size_t)written;
    }
    return 0;
}

static int http_response(
    int fd,
    int status,
    const char* reason,
    const char* content_type,
    const char* body,
    size_t body_size)
{
    char header[512];
    int written = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "\r\n",
        status, reason, content_type, body_size);

    if (written <= 0 || (size_t)written >= sizeof(header)) {
        return -1;
    }
    if (write_all(fd, header, (size_t)written) != 0) {
        return -1;
    }
    return body_size ? write_all(fd, body, body_size) : 0;
}

static int http_text(int fd, int status, const char* reason, const char* body)
{
    return http_response(fd, status, reason, "text/plain; charset=utf-8", body, strlen(body));
}

static bool read_request_line(int fd, char* method, size_t method_size, char* target, size_t target_size)
{
    char request[SM_HTTP_REQUEST_MAX];
    size_t used = 0;
    char* line_end;
    char* first_space;
    char* second_space;

    while (used + 1 < sizeof(request)) {
        ssize_t got = recv(fd, request + used, sizeof(request) - used - 1, 0);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (got == 0) {
            return false;
        }
        used += (size_t)got;
        request[used] = '\0';
        if (strstr(request, "\r\n\r\n") || strstr(request, "\n\n")) {
            break;
        }
    }

    line_end = strstr(request, "\r\n");
    if (!line_end) {
        line_end = strchr(request, '\n');
    }
    if (!line_end) {
        return false;
    }
    *line_end = '\0';

    first_space = strchr(request, ' ');
    if (!first_space) {
        return false;
    }
    *first_space = '\0';
    second_space = strchr(first_space + 1, ' ');
    if (!second_space) {
        return false;
    }
    *second_space = '\0';

    if (strlen(request) >= method_size || strlen(first_space + 1) >= target_size) {
        return false;
    }
    strcpy(method, request);
    strcpy(target, first_space + 1);
    return true;
}

static bool route_inbox(
    const sm_configuration* configuration,
    const char* path,
    char* email,
    size_t email_size,
    const char** action,
    const char** id,
    const char** verb)
{
    const char* p = path + strlen("/inbox/");
    const char* slash = strchr(p, '/');
    size_t email_len;

    if (!starts_with(path, "/inbox/") || !slash) {
        (void)configuration;
        return false;
    }

    email_len = (size_t)(slash - p);
    if (!url_decode(email, email_size, p, email_len)) {
        return false;
    }

    p = slash + 1;
    slash = strchr(p, '/');
    if (!slash) {
        if (strcmp(p, "all") == 0 || strcmp(p, "unread") == 0 || strcmp(p, "wait") == 0) {
            *action = p;
            *id = NULL;
        } else {
            *action = NULL;
            *id = p;
        }
        *verb = NULL;
        return true;
    }

    *action = NULL;
    *id = p;
    *(char*)slash = '\0';
    *verb = slash + 1;
    return true;
}

static bool find_path(const char* path, struct stat* st)
{
    return stat(path, st) == 0 && S_ISREG(st->st_mode);
}

static bool find_message(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* id,
    char* path,
    size_t path_size,
    bool* read)
{
    char unread_path[SM_PATH_MAX];
    char read_path[SM_PATH_MAX];
    struct stat st;

    if (!sm_mailbox_message_paths(configuration, direction, id,
            unread_path, sizeof(unread_path), read_path, sizeof(read_path))) {
        return false;
    }

    if (find_path(unread_path, &st)) {
        snprintf(path, path_size, "%s", unread_path);
        *read = false;
        return true;
    }
    if (find_path(read_path, &st)) {
        snprintf(path, path_size, "%s", read_path);
        *read = true;
        return true;
    }
    return false;
}

static int compare_messages_desc(const void* left, const void* right)
{
    const sm_http_message* a = left;
    const sm_http_message* b = right;
    return strcmp(b->id, a->id);
}

static size_t collect_messages(
    const char* dir_path,
    sm_http_message* messages,
    size_t capacity,
    bool unread_only)
{
    DIR* dir = opendir(dir_path);
    struct dirent* entry;
    size_t count = 0;

    if (!dir) {
        return 0;
    }

    while ((entry = readdir(dir)) != NULL) {
        char path[SM_PATH_MAX];
        char id[256];
        bool read;
        struct stat st;
        int written;

        if (!sm_mailbox_message_id_from_filename(entry->d_name, id, sizeof(id), &read)) {
            continue;
        }
        if (unread_only && read) {
            continue;
        }
        written = snprintf(path, sizeof(path), "%s/%s", dir_path, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(path)) {
            continue;
        }
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (count < capacity) {
            snprintf(messages[count].id, sizeof(messages[count].id), "%s", id);
            messages[count].read = read;
            messages[count].size = st.st_size;
            count++;
        }
    }

    closedir(dir);
    qsort(messages, count, sizeof(messages[0]), compare_messages_desc);
    return count;
}

static int list_messages(
    int fd,
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    bool unread_only,
    int limit)
{
    char dir[SM_PATH_MAX];
    sm_http_message messages[SM_HTTP_LIMIT_MAX];
    char body[SM_HTTP_LIMIT_MAX * 96 + 4];
    size_t count;
    size_t used = 0;

    if (!sm_mailbox_build_dir(configuration, direction, dir, sizeof(dir))) {
        return http_text(fd, 400, "Bad Request", "bad mailbox\n");
    }
    count = collect_messages(dir, messages, SM_HTTP_LIMIT_MAX, unread_only);

    body[used++] = '[';
    for (size_t i = 0; i < count && i < (size_t)limit && used < sizeof(body); i++) {
        int written = snprintf(body + used, sizeof(body) - used,
            "%s{\"id\":\"%s\",\"read\":%s,\"size\":%lld}",
            i ? "," : "", messages[i].id, messages[i].read ? "true" : "false",
            (long long)messages[i].size);
        if (written <= 0 || (size_t)written >= sizeof(body) - used) {
            break;
        }
        used += (size_t)written;
    }
    if (used + 2 <= sizeof(body)) {
        body[used++] = ']';
        body[used++] = '\n';
    }

    return http_response(fd, 200, "OK", "application/json", body, used);
}

static int send_file(int fd, const char* path, bool mark_read)
{
    FILE* file = fopen(path, "rb");
    char header[512];
    char buffer[8192];
    struct stat st;
    int written;

    if (!file) {
        return http_text(fd, 404, "Not Found", "message not found\n");
    }
    if (stat(path, &st) != 0) {
        fclose(file);
        return http_text(fd, 404, "Not Found", "message not found\n");
    }

    written = snprintf(header, sizeof(header),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: message/rfc822\r\n"
        "Content-Length: %lld\r\n"
        "Connection: close\r\n"
        "\r\n",
        (long long)st.st_size);
    if (written <= 0 || (size_t)written >= sizeof(header) ||
        write_all(fd, header, (size_t)written) != 0) {
        fclose(file);
        return -1;
    }

    for (;;) {
        size_t got = fread(buffer, 1, sizeof(buffer), file);
        if (got > 0 && write_all(fd, buffer, got) != 0) {
            fclose(file);
            return -1;
        }
        if (got < sizeof(buffer)) {
            break;
        }
    }
    fclose(file);

    (void)mark_read;
    return 0;
}

static int mark_message(
    int fd,
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* id,
    bool make_read)
{
    char unread_path[SM_PATH_MAX];
    char read_path[SM_PATH_MAX];
    const char* from;
    const char* to;

    if (!sm_mailbox_message_paths(configuration, direction, id,
            unread_path, sizeof(unread_path), read_path, sizeof(read_path))) {
        return http_text(fd, 400, "Bad Request", "bad message id\n");
    }

    from = make_read ? unread_path : read_path;
    to = make_read ? read_path : unread_path;
    if (rename(from, to) != 0) {
        if (errno == ENOENT && access(to, F_OK) == 0) {
            return http_response(fd, 204, "No Content", "text/plain", "", 0);
        }
        return http_text(fd, 404, "Not Found", "message not found\n");
    }

    return http_response(fd, 204, "No Content", "text/plain", "", 0);
}

static int delete_message(
    int fd,
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    const char* id)
{
    char path[SM_PATH_MAX];
    bool read;

    if (!find_message(configuration, direction, id, path, sizeof(path), &read)) {
        return http_text(fd, 404, "Not Found", "message not found\n");
    }
    if (unlink(path) != 0) {
        return http_text(fd, 500, "Internal Server Error", "delete failed\n");
    }
    return http_response(fd, 204, "No Content", "text/plain", "", 0);
}

static bool newest_unread(
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    char* id,
    size_t id_size)
{
    char dir[SM_PATH_MAX];
    sm_http_message messages[SM_HTTP_LIMIT_MAX];

    if (!sm_mailbox_build_dir(configuration, direction, dir, sizeof(dir))) {
        return false;
    }
    if (collect_messages(dir, messages, 1, true) == 0) {
        return false;
    }
    snprintf(id, id_size, "%s", messages[0].id);
    return true;
}

static int wait_message(
    int fd,
    const sm_configuration* configuration,
    const sm_mailbox_direction* direction,
    int timeout_seconds)
{
    time_t deadline = time(NULL) + timeout_seconds;

    do {
        char id[256];
        char unread_path[SM_PATH_MAX];
        char read_path[SM_PATH_MAX];

        if (newest_unread(configuration, direction, id, sizeof(id)) &&
            sm_mailbox_message_paths(configuration, direction, id,
                unread_path, sizeof(unread_path), read_path, sizeof(read_path))) {
            if (rename(unread_path, read_path) == 0) {
                return send_file(fd, read_path, false);
            }
        }
        usleep(100000);
    } while (time(NULL) < deadline);

    return http_response(fd, 204, "No Content", "text/plain", "", 0);
}

static int help(int fd)
{
    static const char body[] =
        "simple-mailbox HTTP API\n"
        "\n"
        "GET /help\n"
        "GET /inbox/<email>/all?limit=50\n"
        "GET /inbox/<email>/unread?limit=50\n"
        "GET /inbox/<email>/wait?timeout=30\n"
        "GET /inbox/<email>/<id>\n"
        "PUT /inbox/<email>/<id>/read\n"
        "PUT /inbox/<email>/<id>/unread\n"
        "DELETE /inbox/<email>/<id>\n"
        "\n"
        "<email> is matched case-insensitively against base_domain.\n";

    return http_response(fd, 200, "OK", "text/plain; charset=utf-8", body, sizeof(body) - 1);
}

static int handle_client(sm_context* ctx, int fd)
{
    char method[16];
    char target[SM_HTTP_REQUEST_MAX];
    char path[SM_HTTP_REQUEST_MAX];
    char email[256];
    char message_path[SM_PATH_MAX];
    char* query = "";
    const char* action;
    const char* id;
    const char* verb;
    sm_mailbox_direction direction;
    bool read;
    int limit;

    if (!read_request_line(fd, method, sizeof(method), target, sizeof(target))) {
        return http_text(fd, 400, "Bad Request", "bad request\n");
    }

    snprintf(path, sizeof(path), "%s", target);
    query = strchr(path, '?');
    if (query) {
        *query++ = '\0';
    } else {
        query = "";
    }

    if (strcasecmp(method, "GET") == 0 && strcmp(path, "/help") == 0) {
        return help(fd);
    }

    if (!route_inbox(&ctx->configuration, path, email, sizeof(email), &action, &id, &verb)) {
        return http_text(fd, 404, "Not Found", "not found\n");
    }
    if (!sm_mailbox_parse_address(&ctx->configuration, email, &direction)) {
        return http_text(fd, 400, "Bad Request", "bad mailbox\n");
    }

    if (action) {
        if (strcasecmp(method, "GET") != 0) {
            return http_text(fd, 405, "Method Not Allowed", "method not allowed\n");
        }
        if (strcmp(action, "all") == 0) {
            limit = parse_uint_query(query, "limit", 50, 1, SM_HTTP_LIMIT_MAX);
            return list_messages(fd, &ctx->configuration, &direction, false, limit);
        }
        if (strcmp(action, "unread") == 0) {
            limit = parse_uint_query(query, "limit", 50, 1, SM_HTTP_LIMIT_MAX);
            return list_messages(fd, &ctx->configuration, &direction, true, limit);
        }
        if (strcmp(action, "wait") == 0) {
            int timeout = parse_uint_query(query, "timeout", 30, 0, 300);
            return wait_message(fd, &ctx->configuration, &direction, timeout);
        }
        return http_text(fd, 404, "Not Found", "not found\n");
    }

    if (strcasecmp(method, "GET") == 0 && verb == NULL) {
        if (!find_message(&ctx->configuration, &direction, id, message_path, sizeof(message_path), &read)) {
            return http_text(fd, 404, "Not Found", "message not found\n");
        }
        return send_file(fd, message_path, false);
    }
    if (strcasecmp(method, "PUT") == 0 && verb && strcmp(verb, "read") == 0) {
        return mark_message(fd, &ctx->configuration, &direction, id, true);
    }
    if (strcasecmp(method, "PUT") == 0 && verb && strcmp(verb, "unread") == 0) {
        return mark_message(fd, &ctx->configuration, &direction, id, false);
    }
    if (strcasecmp(method, "DELETE") == 0 && verb == NULL) {
        return delete_message(fd, &ctx->configuration, &direction, id);
    }

    return http_text(fd, 404, "Not Found", "not found\n");
}

static int open_server_socket(const char* host, unsigned short port_value)
{
    struct addrinfo hints;
    struct addrinfo* result = NULL;
    char port[16];
    int error;
    int fd = -1;
    int yes = 1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    snprintf(port, sizeof(port), "%u", port_value);
    error = getaddrinfo(host, port, &hints, &result);
    if (error != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(error));
        return -1;
    }

    for (struct addrinfo* item = result; item; item = item->ai_next) {
        fd = socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd < 0) {
            continue;
        }

        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(fd, item->ai_addr, item->ai_addrlen) == 0 && listen(fd, 16) == 0) {
            break;
        }

        close(fd);
        fd = -1;
    }

    freeaddrinfo(result);
    return fd;
}

int sm_http_serve(sm_context* ctx)
{
    int server_fd = open_server_socket(
        ctx->configuration.http_listen_host,
        ctx->configuration.http_listen_port);
    signal(SIGPIPE, SIG_IGN);

    if (server_fd < 0) {
        perror("http listen");
        return 1;
    }

    fprintf(stderr, "simple-mailbox HTTP listening on %s:%u\n",
        ctx->configuration.http_listen_host,
        ctx->configuration.http_listen_port);

    for (;;) {
        int client_fd = accept(server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("http accept");
            close(server_fd);
            return 1;
        }

        handle_client(ctx, client_fd);
        close(client_fd);
    }
}
