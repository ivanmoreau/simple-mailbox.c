#include "smtp.h"

#include "bearssl.h"

#include <ctype.h>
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

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define SM_SMTP_LINE_MAX 8192
#define SM_SMTP_RECIPIENT_MAX 64
#define SM_SMTP_MESSAGE_MAX (16u * 1024u * 1024u)

typedef struct {
    sm_context* ctx;
    int fd;
    bool greeted;
    bool mail_from_seen;
    bool tls_active;
    br_ssl_server_context tls;
    br_sslio_context tls_io;
    br_skey_decoder_context tls_key;
    br_x509_certificate tls_chain[1];
    unsigned char tls_buffer[BR_SSL_BUFSIZE_BIDI];
    sm_mailbox_direction recipients[SM_SMTP_RECIPIENT_MAX];
    size_t recipient_count;
} sm_smtp_session;

static bool read_file_into_arena(sm_context* ctx, const char* path, unsigned char** out, size_t* out_size)
{
    FILE* file;
    long length;
    unsigned char* data;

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
    if (length <= 0) {
        fclose(file);
        return false;
    }
    rewind(file);

    data = sm_malloc(ctx->arena, (size_t)length);
    if (!data) {
        fclose(file);
        return false;
    }
    if (fread(data, 1, (size_t)length, file) != (size_t)length) {
        fclose(file);
        return false;
    }
    fclose(file);

    *out = data;
    *out_size = (size_t)length;
    return true;
}

static bool load_tls_assets(sm_smtp_session* session)
{
    unsigned char* cert_data;
    unsigned char* key_data;
    size_t cert_size;
    size_t key_size;
    int error;

    if (!sm_configuration_has_tls(&session->ctx->configuration)) {
        return false;
    }

    if (!read_file_into_arena(session->ctx,
            session->ctx->configuration.tls_certificate_path, &cert_data, &cert_size)) {
        return false;
    }
    if (!read_file_into_arena(session->ctx,
            session->ctx->configuration.tls_private_key_path, &key_data, &key_size)) {
        return false;
    }

    br_skey_decoder_init(&session->tls_key);
    br_skey_decoder_push(&session->tls_key, key_data, key_size);
    error = br_skey_decoder_last_error(&session->tls_key);
    if (error != 0 || br_skey_decoder_key_type(&session->tls_key) != BR_KEYTYPE_RSA) {
        fprintf(stderr, "TLS private key decode failed: %d\n", error);
        return false;
    }

    session->tls_chain[0].data = cert_data;
    session->tls_chain[0].data_len = cert_size;
    return true;
}

static int socket_read(void* ctx, unsigned char* buffer, size_t size)
{
    int fd = *(int*)ctx;

    for (;;) {
        ssize_t got = recv(fd, buffer, size, 0);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        return (int)got;
    }
}

static int socket_write(void* ctx, const unsigned char* buffer, size_t size)
{
    int fd = *(int*)ctx;

    for (;;) {
        ssize_t written = send(fd, buffer, size, 0);
        if (written <= 0) {
            if (written < 0 && errno == EINTR) {
                continue;
            }
            return -1;
        }

        return (int)written;
    }
}

static int session_write(sm_smtp_session* session, const char* data, size_t size)
{
    while (size > 0) {
        ssize_t written;

        if (session->tls_active) {
            int result = br_sslio_write(&session->tls_io, data, size);
            if (result < 0) {
                return -1;
            }
            written = result;
        } else {
            written = send(session->fd, data, size, 0);
        }

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }

        data += written;
        size -= (size_t)written;
    }

    if (session->tls_active && br_sslio_flush(&session->tls_io) < 0) {
        return -1;
    }

    return 0;
}

static int send_line(sm_smtp_session* session, const char* line)
{
    if (session_write(session, line, strlen(line)) != 0) {
        return -1;
    }
    return session_write(session, "\r\n", 2);
}

static int session_read_byte(sm_smtp_session* session, char* out)
{
    if (session->tls_active) {
        int result = br_sslio_read(&session->tls_io, out, 1);
        if (result < 0) {
            return -1;
        }
        return result;
    }

    for (;;) {
        ssize_t got = recv(session->fd, out, 1, 0);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        return (int)got;
    }
}

static ssize_t read_line(sm_smtp_session* session, char* buffer, size_t capacity)
{
    size_t length = 0;

    if (capacity == 0) {
        return -1;
    }

    while (length + 1 < capacity) {
        char c;
        int got = session_read_byte(session, &c);
        if (got < 0) {
            return -1;
        }
        if (got == 0) {
            if (length == 0) {
                return -2;
            }
            break;
        }

        if (c == '\n') {
            break;
        }
        if (c != '\r') {
            buffer[length++] = c;
        }
    }

    buffer[length] = '\0';
    return (ssize_t)length;
}

static char* skip_spaces(char* value)
{
    while (*value && isspace((unsigned char)*value)) {
        value++;
    }
    return value;
}

static bool starts_with_case(const char* value, const char* prefix)
{
    return strncasecmp(value, prefix, strlen(prefix)) == 0;
}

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

static bool parse_recipient_command(const sm_configuration* configuration, char* command, sm_mailbox_direction* out)
{
    char* address;
    char* address_end;
    char* at;
    char* plus;
    char* domain_end;
    size_t domain_len;
    size_t local_len;
    size_t sublocal_len;

    memset(out, 0, sizeof(*out));

    if (!starts_with_case(command, "RCPT")) {
        return false;
    }

    address = command + 4;
    address = skip_spaces(address);
    if (!starts_with_case(address, "TO:")) {
        return false;
    }
    address += 3;
    address = skip_spaces(address);

    if (*address == '<') {
        address++;
        address_end = strchr(address, '>');
        if (!address_end) {
            return false;
        }
        *address_end = '\0';
    }

    at = strrchr(address, '@');
    if (!at || at == address) {
        return false;
    }

    domain_end = at + 1;
    while (*domain_end && !isspace((unsigned char)*domain_end)) {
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

bool sm_smtp_parse_recipient(
    const sm_configuration* configuration,
    const char* recipient,
    sm_mailbox_direction* out)
{
    char command[SM_SMTP_LINE_MAX];

    if (snprintf(command, sizeof(command), "RCPT TO:<%s>", recipient) >= (int)sizeof(command)) {
        return false;
    }

    return parse_recipient_command(configuration, command, out);
}

static bool mkdir_recursive(const char* path)
{
    char tmp[PATH_MAX];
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

static bool build_mailbox_dir(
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

static bool save_message(
    sm_smtp_session* session,
    const sm_mailbox_direction* direction,
    const char* data,
    size_t size,
    size_t index)
{
    char dir[PATH_MAX];
    char path[PATH_MAX];
    FILE* file;
    struct timespec ts;
    int written;

    if (!build_mailbox_dir(&session->ctx->configuration, direction, dir, sizeof(dir))) {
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

static int receive_data(sm_smtp_session* session)
{
    char line[SM_SMTP_LINE_MAX];
    char* message;
    size_t used = 0;
    bool too_large = false;
    ssize_t length;

    if (session->recipient_count == 0) {
        return send_line(session, "503 Need RCPT TO before DATA");
    }

    if (send_line(session, "354 End data with <CR><LF>.<CR><LF>") != 0) {
        return -1;
    }

    message = sm_malloc(session->ctx->arena, SM_SMTP_MESSAGE_MAX);
    if (!message) {
        return send_line(session, "452 Insufficient system storage");
    }

    while ((length = read_line(session, line, sizeof(line))) >= 0) {
        size_t offset = 0;
        size_t line_size;

        if (strcmp(line, ".") == 0) {
            break;
        }
        if (line[0] == '.') {
            offset = 1;
        }

        line_size = strlen(line + offset);
        if (used + line_size + 2 > SM_SMTP_MESSAGE_MAX) {
            too_large = true;
            continue;
        }

        memcpy(message + used, line + offset, line_size);
        used += line_size;
        memcpy(message + used, "\r\n", 2);
        used += 2;
    }

    if (length < 0) {
        sm_free(session->ctx->arena, message);
        return -1;
    }

    if (too_large) {
        sm_free(session->ctx->arena, message);
        return send_line(session, "552 Message exceeds local size limit");
    }

    for (size_t i = 0; i < session->recipient_count; i++) {
        if (!save_message(session, &session->recipients[i], message, used, i)) {
            sm_free(session->ctx->arena, message);
            return send_line(session, "451 Could not save message");
        }
    }

    sm_free(session->ctx->arena, message);
    session->mail_from_seen = false;
    session->recipient_count = 0;
    return send_line(session, "250 Message accepted");
}

static int handle_ehlo(sm_smtp_session* session, const char* domain)
{
    (void)domain;

    if (send_line(session, "250-simple-mailbox") != 0) {
        return -1;
    }
    if (send_line(session, "250-8BITMIME") != 0) {
        return -1;
    }
    if (send_line(session, "250-SIZE 16777216") != 0) {
        return -1;
    }
    if (!session->tls_active) {
        if (send_line(session, "250-STARTTLS") != 0) {
            return -1;
        }
    }

    session->greeted = true;
    return send_line(session, "250 OK");
}

static int handle_starttls(sm_smtp_session* session)
{
    if (session->tls_active) {
        return send_line(session, "503 TLS is already active");
    }
    if (!load_tls_assets(session)) {
        return send_line(session, "454 TLS not available");
    }
    if (send_line(session, "220 Ready to start TLS") != 0) {
        return -1;
    }

    br_ssl_server_init_full_rsa(&session->tls,
        session->tls_chain, 1, br_skey_decoder_get_rsa(&session->tls_key));
    br_ssl_engine_set_buffer(&session->tls.eng,
        session->tls_buffer, sizeof(session->tls_buffer), 1);
    if (!br_ssl_server_reset(&session->tls)) {
        return -1;
    }
    br_sslio_init(&session->tls_io, &session->tls.eng,
        socket_read, &session->fd, socket_write, &session->fd);

    session->tls_active = true;
    session->greeted = false;
    session->mail_from_seen = false;
    session->recipient_count = 0;
    return 0;
}

static int handle_session(sm_context* ctx, int fd)
{
    char line[SM_SMTP_LINE_MAX];
    sm_smtp_session session;
    ssize_t length;

    memset(&session, 0, sizeof(session));
    session.ctx = ctx;
    session.fd = fd;

    if (send_line(&session, "220 simple-mailbox ESMTP ready") != 0) {
        return -1;
    }

    while ((length = read_line(&session, line, sizeof(line))) >= 0) {
        char* args = strchr(line, ' ');
        if (args) {
            *args++ = '\0';
            args = skip_spaces(args);
        } else {
            args = line + strlen(line);
        }

        if (strcasecmp(line, "EHLO") == 0) {
            if (handle_ehlo(&session, args) != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "HELO") == 0) {
            session.greeted = true;
            if (send_line(&session, "250 simple-mailbox") != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "STARTTLS") == 0) {
            if (handle_starttls(&session) != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "NOOP") == 0) {
            if (send_line(&session, "250 OK") != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "RSET") == 0) {
            session.mail_from_seen = false;
            session.recipient_count = 0;
            if (send_line(&session, "250 OK") != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "QUIT") == 0) {
            send_line(&session, "221 Bye");
            return 0;
        } else if (strcasecmp(line, "MAIL") == 0) {
            if (!session.greeted) {
                if (send_line(&session, "503 Send EHLO or HELO first") != 0) {
                    return -1;
                }
                continue;
            }
            if (!starts_with_case(args, "FROM:")) {
                if (send_line(&session, "501 Expected MAIL FROM") != 0) {
                    return -1;
                }
                continue;
            }
            session.mail_from_seen = true;
            session.recipient_count = 0;
            if (send_line(&session, "250 Sender OK") != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "RCPT") == 0) {
            char rcpt_line[SM_SMTP_LINE_MAX];
            if (!session.mail_from_seen) {
                if (send_line(&session, "503 Need MAIL FROM before RCPT TO") != 0) {
                    return -1;
                }
                continue;
            }
            if (session.recipient_count >= SM_SMTP_RECIPIENT_MAX) {
                if (send_line(&session, "452 Too many recipients") != 0) {
                    return -1;
                }
                continue;
            }
            snprintf(rcpt_line, sizeof(rcpt_line), "RCPT %s", args);
            if (!parse_recipient_command(&ctx->configuration, rcpt_line, &session.recipients[session.recipient_count])) {
                if (send_line(&session, "550 Recipient rejected") != 0) {
                    return -1;
                }
                continue;
            }
            session.recipient_count++;
            if (send_line(&session, "250 Recipient OK") != 0) {
                return -1;
            }
        } else if (strcasecmp(line, "DATA") == 0) {
            if (receive_data(&session) != 0) {
                return -1;
            }
        } else {
            if (send_line(&session, "502 Command not implemented") != 0) {
                return -1;
            }
        }
    }

    return length == -2 ? 0 : -1;
}

static int open_server_socket(const sm_configuration* configuration)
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

    snprintf(port, sizeof(port), "%u", configuration->listen_port);
    error = getaddrinfo(configuration->listen_host, port, &hints, &result);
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

int sm_smtp_serve(sm_context* ctx)
{
    int server_fd = open_server_socket(&ctx->configuration);
    signal(SIGPIPE, SIG_IGN);

    if (server_fd < 0) {
        perror("listen");
        return 1;
    }

    fprintf(stderr, "simple-mailbox listening on %s:%u for %s into %s\n",
        ctx->configuration.listen_host,
        ctx->configuration.listen_port,
        ctx->configuration.base_domain,
        ctx->configuration.storage_path);

    for (;;) {
        int client_fd = accept(server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            close(server_fd);
            return 1;
        }

        handle_session(ctx, client_fd);
        close(client_fd);
    }
}
