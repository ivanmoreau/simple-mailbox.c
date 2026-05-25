#include "framework.h"

#include "../src/smtp.h"

#include <string.h>

static sm_configuration test_configuration(void)
{
    sm_configuration configuration;

    sm_configuration_defaults(&configuration);
    configuration.base_domain = "example.com";
    return configuration;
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
