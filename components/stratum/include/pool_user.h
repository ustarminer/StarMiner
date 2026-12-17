#pragma once

#include <stdbool.h>
#include <string.h>
#include <strings.h>

// Deny historical factory accounts even when imported from NVS with a different worker.
static inline bool pool_user_is_configured(const char *user)
{
    static const char *const defaults[] = {
        "bc1qnp980s5fpp8l94p5cvttmtdqy8rvrq74qly2yrfmzkdsntqzlc5qkc4rkq",
        "bc1ps34xh754aryvrysgx3l6jrs74drfh2da58ptjfn6027zwsjcxfas5qvxac",
        "replace-this-with-your-btc-address",
    };
    if (!user || !*user || strlen(user) > 255) return false;
    for (const unsigned char *p = (const unsigned char *)user; *p; ++p) {
        if (*p <= ' ' || *p == 127 || *p == '"' || *p == '\\') return false;

        for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i) {
            if (strncasecmp((const char *)p, defaults[i], strlen(defaults[i])) == 0) return false;
        }
    }
    return true;
}
