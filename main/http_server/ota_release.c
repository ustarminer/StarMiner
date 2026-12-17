#include <string.h>
#include "ota_release.h"

static bool parse_version(const char *tag, unsigned parts[3])
{
    if (!tag || *tag++ != 'v') return false;
    for (int i = 0; i < 3; i++) {
        const char *start = tag;
        parts[i] = 0;
        while (*tag >= '0' && *tag <= '9') {
            if (tag - start >= 6) return false;
            parts[i] = parts[i] * 10 + (*tag++ - '0');
        }
        if (tag == start || (*start == '0' && tag - start > 1)) return false;
        if (i < 2 && *tag++ != '.') return false;
    }
    return *tag == '\0';
}

bool ota_release_request(yyjson_val *request, const char *running, ota_release_t *release)
{
    yyjson_val *tag = yyjson_obj_get(request, "tag");
    yyjson_val *digest = yyjson_obj_get(request, "digest");
    const char *version = yyjson_get_str(tag);
    const char *hash = yyjson_get_str(digest);
    unsigned next[3], current[3];
    if (!parse_version(version, next) || strlen(version) != yyjson_get_len(tag) ||
        !hash || yyjson_get_len(digest) != 71 || strncmp(hash, "sha256:", 7) ||
        strspn(hash + 7, "0123456789abcdef") != 64) return false;

    if (parse_version(running, current)) {
        int i = 0;
        while (i < 3 && current[i] == next[i]) i++;
        if (i == 3 || current[i] > next[i]) return false;
    }

    strcpy(release->tag, version);
    strcpy(release->digest, hash);
    return true;
}

uint32_t ota_release_size(yyjson_val *metadata, const ota_release_t *release, uint32_t capacity)
{
    if (!yyjson_is_false(yyjson_obj_get(metadata, "draft")) ||
        !yyjson_is_false(yyjson_obj_get(metadata, "prerelease")) ||
        !yyjson_equals_str(yyjson_obj_get(metadata, "tag_name"), release->tag)) return 0;

    size_t i, count;
    yyjson_val *asset;
    yyjson_arr_foreach(yyjson_obj_get(metadata, "assets"), i, count, asset) {
        if (!yyjson_equals_str(yyjson_obj_get(asset, "name"), "esp-miner.bin")) continue;
        if (!yyjson_equals_str(yyjson_obj_get(asset, "state"), "uploaded") ||
            !yyjson_equals_str(yyjson_obj_get(asset, "digest"), release->digest)) return 0;
        yyjson_val *size = yyjson_obj_get(asset, "size");
        return yyjson_is_uint(size) && yyjson_get_uint(size) <= capacity ? yyjson_get_uint(size) : 0;
    }
    return 0;
}

bool ota_release_cdn(const char *url)
{
    // esp_http_client_get_url returns the parsed host with an explicit port.
    const char *hosts[] = {"https://release-assets.githubusercontent.com:443/",
                           "https://objects.githubusercontent.com:443/"};
    for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
        if (!strncmp(url, hosts[i], strlen(hosts[i]))) return true;
    }
    return false;
}
