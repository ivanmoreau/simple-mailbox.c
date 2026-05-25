#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

#include "src/context.h"
#include "src/http.h"
#include "src/smtp.h"

static pid_t smtp_pid = 0;

static void stop_children(int signal_number)
{
    (void)signal_number;
    if (smtp_pid > 0) {
        kill(smtp_pid, SIGTERM);
    }
    _exit(0);
}

int main(int argc, char** argv)
{
    void* arena_buffer = malloc(SM_ARENA_BYTES);
    sm_context ctx;
    const char* configuration_path = argc > 1 ? argv[1] : "resources/configuration.example.json";

    if (!arena_buffer) {
        fprintf(stderr, "could not allocate %u byte arena\n", SM_ARENA_BYTES);
        return 1;
    }

    ctx.arena = sm_init(arena_buffer, SM_ARENA_BYTES);
    if (!ctx.arena) {
        fprintf(stderr, "could not initialize arena\n");
        free(arena_buffer);
        return 1;
    }

    if (!sm_configuration_load(&ctx, configuration_path, &ctx.configuration)) {
        free(arena_buffer);
        return 1;
    }

    signal(SIGTERM, stop_children);
    signal(SIGINT, stop_children);

    smtp_pid = fork();
    if (smtp_pid < 0) {
        perror("fork");
        free(arena_buffer);
        return 1;
    }
    if (smtp_pid == 0) {
        return sm_smtp_serve(&ctx);
    }

    return sm_http_serve(&ctx);
}
