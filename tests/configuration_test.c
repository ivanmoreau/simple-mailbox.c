#include "framework.h"

#include "../src/context.h"

#include <stdbool.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    void* buffer;
    sm_context ctx;
} unit_context;

static void unit_context_init(unit_context* unit)
{
    unit->buffer = malloc(SM_ARENA_BYTES);
    if (!unit->buffer) {
        abort();
    }

    unit->ctx.arena = sm_init(unit->buffer, SM_ARENA_BYTES);
    if (!unit->ctx.arena) {
        abort();
    }
}

static void unit_context_deinit(unit_context* unit)
{
    free(unit->buffer);
}

static void write_config(char* path, size_t path_size, const char* json)
{
    char template_path[] = "tests/configuration-test-XXXXXX";
    int fd = mkstemp(template_path);

    if (fd < 0) {
        perror("mkstemp");
        abort();
    }

    if (write(fd, json, strlen(json)) < 0) {
        perror("write");
        abort();
    }
    close(fd);

    snprintf(path, path_size, "%s", template_path);
}

test("defaults are usable without a file", {
    sm_configuration configuration;

    sm_configuration_defaults(&configuration);

    expect_to(strcmp(configuration.base_domain, "localhost") == 0, "default domain");
    expect_to(strcmp(configuration.storage_path, "./inbox") == 0, "default storage path");
    expect_to(strcmp(configuration.listen_host, "0.0.0.0") == 0, "default listen host");
    expect(configuration.listen_port, 2525, "default listen port");
    expect_to(strcmp(configuration.http_listen_host, "127.0.0.1") == 0, "default http listen host");
    expect(configuration.http_listen_port, 8080, "default http listen port");
    expect_to(!sm_configuration_has_tls(&configuration), "tls disabled by default");
})

test("loads values from json", {
    unit_context unit;
    sm_configuration configuration;
    char path[PATH_MAX];

    unit_context_init(&unit);
    write_config(path, sizeof(path),
        "{"
        "\"base_domain\":\"example.com\","
        "\"storage_path\":\"/tmp/mail\","
        "\"listen_host\":\"127.0.0.1\","
        "\"listen_port\":2526,"
        "\"http_listen_host\":\"127.0.0.1\","
        "\"http_listen_port\":8081,"
        "\"tls_certificate_path\":\"cert.der\","
        "\"tls_private_key_path\":\"key.der\""
        "}");

    expect_to(sm_configuration_load(&unit.ctx, path, &configuration), "configuration should load");
    expect_to(strcmp(configuration.base_domain, "example.com") == 0, "configured domain");
    expect_to(strcmp(configuration.storage_path, "/tmp/mail") == 0, "configured storage");
    expect_to(strcmp(configuration.listen_host, "127.0.0.1") == 0, "configured host");
    expect(configuration.listen_port, 2526, "configured port");
    expect_to(strcmp(configuration.http_listen_host, "127.0.0.1") == 0, "configured http host");
    expect(configuration.http_listen_port, 8081, "configured http port");
    expect_to(sm_configuration_has_tls(&configuration), "tls enabled when cert and key are present");

    unlink(path);
    unit_context_deinit(&unit);
})

test("rejects invalid listen port", {
    unit_context unit;
    sm_configuration configuration;
    char path[PATH_MAX];
    int stderr_copy;
    int dev_null;
    bool loaded;

    unit_context_init(&unit);
    write_config(path, sizeof(path), "{\"listen_port\":70000}");

    stderr_copy = dup(STDERR_FILENO);
    dev_null = open("/dev/null", O_WRONLY);
    if (dev_null >= 0) {
        dup2(dev_null, STDERR_FILENO);
        close(dev_null);
    }
    loaded = sm_configuration_load(&unit.ctx, path, &configuration);
    if (stderr_copy >= 0) {
        dup2(stderr_copy, STDERR_FILENO);
        close(stderr_copy);
    }

    expect_to(!loaded, "invalid listen port should fail");

    unlink(path);
    unit_context_deinit(&unit);
})
