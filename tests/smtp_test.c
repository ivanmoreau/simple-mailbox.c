#include "framework.h"

#include "../src/smtp.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static sm_configuration test_configuration(void);

typedef struct {
    void* buffer;
    sm_context ctx;
} smtp_unit_context;

static void smtp_unit_context_init(smtp_unit_context* unit)
{
    unit->buffer = malloc(SM_ARENA_BYTES);
    if (!unit->buffer) {
        abort();
    }

    unit->ctx.arena = sm_init(unit->buffer, SM_ARENA_BYTES);
    if (!unit->ctx.arena) {
        abort();
    }
    unit->ctx.configuration = test_configuration();
}

static void smtp_unit_context_deinit(smtp_unit_context* unit)
{
    free(unit->buffer);
}

static sm_configuration test_configuration(void)
{
    sm_configuration configuration;

    sm_configuration_defaults(&configuration);
    configuration.base_domain = "example.com";
    return configuration;
}

static int run_smtp_session_script(sm_context* context, const char* script)
{
    int sockets[2];
    int result;

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
        abort();
    }

    if (send(sockets[1], script, strlen(script), 0) < 0) {
        abort();
    }
    shutdown(sockets[1], SHUT_WR);

    result = sm_smtp_handle_session(context, sockets[0]);

    close(sockets[0]);
    close(sockets[1]);
    return result;
}

static int run_smtp_session_script_quietly(sm_context* context, const char* script)
{
    int stderr_copy = dup(STDERR_FILENO);
    int dev_null = open("/dev/null", O_WRONLY);
    int result;

    if (dev_null >= 0) {
        dup2(dev_null, STDERR_FILENO);
        close(dev_null);
    }

    result = run_smtp_session_script(context, script);

    if (stderr_copy >= 0) {
        dup2(stderr_copy, STDERR_FILENO);
        close(stderr_copy);
    }
    return result;
}

test("recipient parser lowercases local and sublocal", {
    sm_configuration configuration = test_configuration();
    sm_mailbox_direction direction;

    expect_to(sm_smtp_parse_recipient(&configuration, "Foo+Bar@Example.COM", &direction),
        "mixed-case recipient should parse");
    expect_to(strcmp(direction.local, "foo") == 0, "local should be lowercased");
    expect_to(direction.has_sublocal, "plus address should set sublocal");
    expect_to(strcmp(direction.sublocal, "bar") == 0, "sublocal should be lowercased");
})

test("recipient parser accepts plain local mailbox", {
    sm_configuration configuration = test_configuration();
    sm_mailbox_direction direction;

    expect_to(sm_smtp_parse_recipient(&configuration, "Inbox@example.com", &direction),
        "plain recipient should parse");
    expect_to(strcmp(direction.local, "inbox") == 0, "plain local should be lowercased");
    expect_to(!direction.has_sublocal, "plain recipient should not set sublocal");
})

test("recipient parser rejects foreign domains", {
    sm_configuration configuration = test_configuration();
    sm_mailbox_direction direction;

    expect_to(!sm_smtp_parse_recipient(&configuration, "person@other.example", &direction),
        "foreign domain should be rejected");
})

test("recipient parser rejects unsafe path characters", {
    sm_configuration configuration = test_configuration();
    sm_mailbox_direction direction;

    expect_to(!sm_smtp_parse_recipient(&configuration, "../escape@example.com", &direction),
        "path traversal local should be rejected");
    expect_to(!sm_smtp_parse_recipient(&configuration, "safe+../escape@example.com", &direction),
        "path traversal sublocal should be rejected");
})

test("starttls session returns tls assets to arena", {
    smtp_unit_context unit;
    size_t free_before;

    smtp_unit_context_init(&unit);
    unit.ctx.configuration.tls_certificate_path = "resources/test-cert.der";
    unit.ctx.configuration.tls_private_key_path = "resources/test-key.der";
    free_before = sm_arena_free_size(unit.ctx.arena);

    expect(run_smtp_session_script(&unit.ctx, "EHLO example.net\r\nSTARTTLS\r\n"),
        -1,
        "session should stop when client closes before TLS handshake");
    expect(sm_arena_free_size(unit.ctx.arena),
        free_before,
        "STARTTLS certificate and key allocations should be freed");

    smtp_unit_context_deinit(&unit);
})

test("failed starttls returns partially loaded tls assets to arena", {
    smtp_unit_context unit;
    size_t free_before;

    smtp_unit_context_init(&unit);
    unit.ctx.configuration.tls_certificate_path = "resources/test-cert.der";
    unit.ctx.configuration.tls_private_key_path = "resources/missing-test-key.der";
    free_before = sm_arena_free_size(unit.ctx.arena);

    expect(run_smtp_session_script_quietly(&unit.ctx, "EHLO example.net\r\nSTARTTLS\r\nQUIT\r\n"),
        0,
        "session should continue after TLS asset load failure");
    expect(sm_arena_free_size(unit.ctx.arena),
        free_before,
        "failed STARTTLS should free the certificate allocation");

    smtp_unit_context_deinit(&unit);
})
