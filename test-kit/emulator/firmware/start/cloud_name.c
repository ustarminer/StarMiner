/*
 * cloud_name.c - tells the firmware in the emulator where the test cloud is
 *
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 * The text of the licence is in the file LICENSE.
 *
 *
 * The miner knows its cloud by name, and the certificate has to be for that name. The cloud of the
 * tests is called cloud.test, and no name server in the world knows it (names that end in .test are
 * reserved for this). It is a program on the computer that runs the emulator, and from inside the
 * emulator that computer always has the same address.
 */

#include <stdbool.h>
#include <string.h>

#include "lwip/netdb.h"

int __real_lwip_getaddrinfo(const char *name, const char *service, const struct addrinfo *hints, struct addrinfo **found);

int __wrap_lwip_getaddrinfo(const char *name, const char *service, const struct addrinfo *hints, struct addrinfo **found)
{
    const bool is_test_cloud = name && strcmp(name, "cloud.test") == 0;
    return __real_lwip_getaddrinfo(is_test_cloud ? "10.0.2.2" : name, service, hints, found);
}
