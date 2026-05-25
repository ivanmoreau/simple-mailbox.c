#include "framework.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    char root[PATH_MAX];
    char mailbox[PATH_MAX];
    char config[PATH_MAX];
    char log[PATH_MAX];
    unsigned short port;
    pid_t pid;
} smtp_fixture;

static void path_join(char* out, size_t out_size, const char* left, const char* right)
{
    int written = snprintf(out, out_size, "%s/%s", left, right);
    if (written <= 0 || (size_t)written >= out_size) {
        fprintf(stderr, "path too long\n");
        abort();
    }
}

static void write_text_file(const char* path, const char* format, ...)
{
    FILE* file = fopen(path, "wb");
    va_list args;

    if (!file) {
        perror(path);
        abort();
    }

    va_start(args, format);
    vfprintf(file, format, args);
    va_end(args);

    if (fclose(file) != 0) {
        perror(path);
        abort();
    }
}

static unsigned short get_free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    socklen_t address_len = sizeof(address);
    unsigned short port;

    if (fd < 0) {
        perror("socket");
        abort();
    }

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;

    if (bind(fd, (struct sockaddr*)&address, sizeof(address)) != 0 ||
        getsockname(fd, (struct sockaddr*)&address, &address_len) != 0) {
        perror("bind");
        close(fd);
        abort();
    }

    port = ntohs(address.sin_port);
    close(fd);
    return port;
}

static bool can_connect(unsigned short port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    bool ok;

    if (fd < 0) {
        return false;
    }

    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);

    ok = connect(fd, (struct sockaddr*)&address, sizeof(address)) == 0;
    close(fd);
    return ok;
}

static void wait_for_server(unsigned short port)
{
    for (int i = 0; i < 100; i++) {
        if (can_connect(port)) {
            return;
        }
        usleep(50000);
    }

    fprintf(stderr, "server did not start on port %u\n", port);
    abort();
}

static void fixture_start(smtp_fixture* fixture)
{
    char template_path[] = "tests/simple-mailbox-test-XXXXXX";
    int log_fd;

    memset(fixture, 0, sizeof(*fixture));
    if (!mkdtemp(template_path)) {
        perror("mkdtemp");
        abort();
    }

    snprintf(fixture->root, sizeof(fixture->root), "%s", template_path);
    path_join(fixture->mailbox, sizeof(fixture->mailbox), fixture->root, "mailbox");
    path_join(fixture->config, sizeof(fixture->config), fixture->root, "config.json");
    path_join(fixture->log, sizeof(fixture->log), fixture->root, "server.log");
    fixture->port = get_free_port();

    write_text_file(fixture->config,
        "{\n"
        "  \"base_domain\": \"example.com\",\n"
        "  \"storage_path\": \"%s\",\n"
        "  \"listen_host\": \"127.0.0.1\",\n"
        "  \"listen_port\": %u,\n"
        "  \"tls_certificate_path\": \"resources/test-cert.der\",\n"
        "  \"tls_private_key_path\": \"resources/test-key.der\"\n"
        "}\n",
        fixture->mailbox,
        fixture->port);

    fixture->pid = fork();
    if (fixture->pid < 0) {
        perror("fork");
        abort();
    }
    if (fixture->pid == 0) {
        log_fd = open(fixture->log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log_fd >= 0) {
            dup2(log_fd, STDOUT_FILENO);
            dup2(log_fd, STDERR_FILENO);
            close(log_fd);
        }

        execl("./simple-mailbox", "./simple-mailbox", fixture->config, (char*)NULL);
        _exit(127);
    }

    wait_for_server(fixture->port);
}

static void remove_tree(const char* path)
{
    DIR* dir = opendir(path);
    struct dirent* entry;

    if (!dir) {
        unlink(path);
        return;
    }

    while ((entry = readdir(dir)) != NULL) {
        char child[PATH_MAX];

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        path_join(child, sizeof(child), path, entry->d_name);
        remove_tree(child);
    }

    closedir(dir);
    rmdir(path);
}

static void fixture_stop(smtp_fixture* fixture)
{
    int status;

    if (fixture->pid > 0) {
        kill(fixture->pid, SIGTERM);
        waitpid(fixture->pid, &status, 0);
        fixture->pid = 0;
    }

    remove_tree(fixture->root);
}

static int run_process(char* const argv[])
{
    pid_t pid = fork();
    int status;

    if (pid < 0) {
        perror("fork");
        abort();
    }
    if (pid == 0) {
        int dev_null = open("/dev/null", O_WRONLY);
        if (dev_null >= 0) {
            dup2(dev_null, STDOUT_FILENO);
            dup2(dev_null, STDERR_FILENO);
            close(dev_null);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        abort();
    }

    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return 128;
}

static int curl_send(
    smtp_fixture* fixture,
    const char* message_name,
    const char* subject,
    const char* body,
    const char** recipients,
    size_t recipient_count,
    bool starttls)
{
    char url[128];
    char message_path[PATH_MAX];
    char from[] = "sender@example.net";
    char* argv[64];
    size_t argc = 0;

    snprintf(url, sizeof(url), "smtp://127.0.0.1:%u", fixture->port);
    path_join(message_path, sizeof(message_path), fixture->root, message_name);
    write_text_file(message_path, "Subject: %s\r\n\r\n%s\r\n", subject, body);

    argv[argc++] = "curl";
    argv[argc++] = "--silent";
    argv[argc++] = "--show-error";
    argv[argc++] = "--max-time";
    argv[argc++] = "10";
    argv[argc++] = "--url";
    argv[argc++] = url;
    if (starttls) {
        argv[argc++] = "--ssl-reqd";
        argv[argc++] = "--insecure";
    }
    argv[argc++] = "--mail-from";
    argv[argc++] = from;

    for (size_t i = 0; i < recipient_count; i++) {
        argv[argc++] = "--mail-rcpt";
        argv[argc++] = (char*)recipients[i];
    }

    argv[argc++] = "--upload-file";
    argv[argc++] = message_path;
    argv[argc++] = NULL;

    return run_process(argv);
}

static bool ends_with(const char* value, const char* suffix)
{
    size_t value_len = strlen(value);
    size_t suffix_len = strlen(suffix);
    return value_len >= suffix_len &&
        strcmp(value + value_len - suffix_len, suffix) == 0;
}

static size_t count_eml_files(const char* path)
{
    DIR* dir = opendir(path);
    struct dirent* entry;
    size_t count = 0;

    if (!dir) {
        return 0;
    }

    while ((entry = readdir(dir)) != NULL) {
        char child[PATH_MAX];
        struct stat st;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        path_join(child, sizeof(child), path, entry->d_name);
        if (stat(child, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            count += count_eml_files(child);
        } else if (S_ISREG(st.st_mode) && ends_with(entry->d_name, ".eml")) {
            count++;
        }
    }

    closedir(dir);
    return count;
}

static bool find_first_eml(const char* path, char* out, size_t out_size)
{
    DIR* dir = opendir(path);
    struct dirent* entry;

    if (!dir) {
        return false;
    }

    while ((entry = readdir(dir)) != NULL) {
        char child[PATH_MAX];
        struct stat st;

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        path_join(child, sizeof(child), path, entry->d_name);
        if (stat(child, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (find_first_eml(child, out, out_size)) {
                closedir(dir);
                return true;
            }
        } else if (S_ISREG(st.st_mode) && ends_with(entry->d_name, ".eml")) {
            snprintf(out, out_size, "%s", child);
            closedir(dir);
            return true;
        }
    }

    closedir(dir);
    return false;
}

static bool file_contains(const char* path, const char* needle)
{
    FILE* file = fopen(path, "rb");
    char buffer[8192];
    size_t got;
    bool found = false;

    if (!file) {
        return false;
    }

    got = fread(buffer, 1, sizeof(buffer) - 1, file);
    buffer[got] = '\0';
    found = strstr(buffer, needle) != NULL;
    fclose(file);
    return found;
}

static void expect_mailbox_message(
    test_context* ctx,
    smtp_fixture* fixture,
    const char* local,
    const char* sublocal,
    const char* content)
{
    char path[PATH_MAX];
    char local_path[PATH_MAX];
    char message_path[PATH_MAX];

    (void)ctx;

    path_join(local_path, sizeof(local_path), fixture->mailbox, local);
    if (sublocal) {
        path_join(path, sizeof(path), local_path, sublocal);
    } else {
        snprintf(path, sizeof(path), "%s", local_path);
    }

    expect(count_eml_files(path), 1u, "mailbox should contain one message");
    expect_to(find_first_eml(path, message_path, sizeof(message_path)), "mailbox should contain an .eml file");
    expect_to(file_contains(message_path, content), "message should contain expected content");
}

test("normal messages work", {
    smtp_fixture fixture;
    const char* recipients[] = { "normal@example.com" };

    fixture_start(&fixture);
    expect(curl_send(&fixture, "normal.eml", "Normal Message", "plain body", recipients, 1, false),
        0,
        "curl should deliver plain SMTP message");
    expect_mailbox_message(ctx, &fixture, "normal", NULL, "plain body");
    fixture_stop(&fixture);
})

test("starttls messages work", {
    smtp_fixture fixture;
    const char* recipients[] = { "secure@example.com" };

    fixture_start(&fixture);
    expect(curl_send(&fixture, "secure.eml", "TLS Message", "encrypted body", recipients, 1, true),
        0,
        "curl should deliver STARTTLS SMTP message");
    expect_mailbox_message(ctx, &fixture, "secure", NULL, "encrypted body");
    fixture_stop(&fixture);
})

test("case insensitive", {
    smtp_fixture fixture;
    const char* recipients[] = { "MiXeD+SuB@ExAmPlE.CoM" };

    fixture_start(&fixture);
    expect(curl_send(&fixture, "case.eml", "Case Message", "case body", recipients, 1, false),
        0,
        "curl should deliver mixed-case recipient");
    expect_mailbox_message(ctx, &fixture, "mixed", "sub", "case body");
    fixture_stop(&fixture);
})

test("multidestination route to each mailbox", {
    smtp_fixture fixture;
    const char* recipients[] = {
        "one@example.com",
        "two+plus@example.com",
    };

    fixture_start(&fixture);
    expect(curl_send(&fixture, "multi.eml", "Multi Message", "multi body", recipients, 2, false),
        0,
        "curl should deliver multidestination SMTP message");
    expect_mailbox_message(ctx, &fixture, "one", NULL, "multi body");
    expect_mailbox_message(ctx, &fixture, "two", "plus", "multi body");
    fixture_stop(&fixture);
})

test("mails for domains others than base_domain are dropped", {
    smtp_fixture fixture;
    const char* recipients[] = { "outsider@other.example" };

    fixture_start(&fixture);
    expect_to(curl_send(&fixture, "foreign.eml", "Foreign Message", "foreign body", recipients, 1, false) != 0,
        "curl should fail when RCPT domain is rejected");
    expect(count_eml_files(fixture.mailbox), 0u, "foreign-domain mail should not create files");
    fixture_stop(&fixture);
})
