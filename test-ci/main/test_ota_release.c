#include <string.h>
#include "unity.h"
#include "ota_release.h"

#define DIGEST "sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static bool request(const char *tag, const char *running, const char *hash)
{
    char input[256];
    snprintf(input, sizeof(input), "{\"tag\":\"%s\",\"digest\":\"%s\"}", tag, hash);
    yyjson_doc *doc = yyjson_read(input, strlen(input), 0);
    ota_release_t release;
    bool ok = ota_release_request(yyjson_doc_get_root(doc), running, &release);
    yyjson_doc_free(doc);
    return ok;
}

TEST_CASE("OTA accepts numeric upgrades and an initial development build", "[ota]")
{
    TEST_ASSERT_TRUE(request("v1.10.0", "v1.9.9", DIGEST));
    TEST_ASSERT_TRUE(request("v1.0.0", "ed46809", DIGEST));
    TEST_ASSERT_FALSE(request("v1.0.0", "v1.0.0", DIGEST));
    TEST_ASSERT_FALSE(request("v1.0.0", "v2.0.0", DIGEST));
}

TEST_CASE("OTA rejects malformed versions and digests", "[ota]")
{
    TEST_ASSERT_FALSE(request("v1.0.0-beta", "dev", DIGEST));
    TEST_ASSERT_FALSE(request("v01.0.0", "dev", DIGEST));
    TEST_ASSERT_FALSE(request("v1000000.0.0", "dev", DIGEST));
    TEST_ASSERT_FALSE(request("v1.0.0/extra", "dev", DIGEST));
    TEST_ASSERT_FALSE(request("v1.2.3", "dev", "sha256:abcd"));
    TEST_ASSERT_FALSE(request("v1.2.3", "dev", DIGEST "a"));
}

static uint32_t metadata(const char *flags, const char *name, const char *digest, int size)
{
    char json[512];
    snprintf(json, sizeof(json), "{\"tag_name\":\"v1.2.3\",%s,\"assets\":[{\"name\":\"%s\","
             "\"state\":\"uploaded\",\"size\":%d,\"digest\":\"%s\"}]}", flags, name, size, digest);
    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    ota_release_t release = {"v1.2.3", DIGEST};
    uint32_t result = ota_release_size(yyjson_doc_get_root(doc), &release, 4096);
    yyjson_doc_free(doc);
    return result;
}

TEST_CASE("OTA only accepts the matching stable app within partition limits", "[ota]")
{
    const char *stable = "\"draft\":false,\"prerelease\":false";
    TEST_ASSERT_EQUAL(4096, metadata(stable, "esp-miner.bin", DIGEST, 4096));
    TEST_ASSERT_EQUAL(0, metadata(stable, "esp-miner.bin", DIGEST, 4097));
    TEST_ASSERT_EQUAL(0, metadata(stable, "esp-miner.bin", DIGEST, -1));
    TEST_ASSERT_EQUAL(0, metadata(stable, "esp-miner-factory.bin", DIGEST, 1024));
    TEST_ASSERT_EQUAL(0, metadata(stable, "esp-miner.bin", "other", 1024));
    TEST_ASSERT_EQUAL(0, metadata("\"draft\":false,\"prerelease\":true", "esp-miner.bin", DIGEST, 1024));
    TEST_ASSERT_EQUAL(0, metadata("\"draft\":true,\"prerelease\":false", "esp-miner.bin", DIGEST, 1024));
}

TEST_CASE("OTA permits GitHub asset HTTPS redirects only", "[ota]")
{
    TEST_ASSERT_TRUE(ota_release_cdn("https://release-assets.githubusercontent.com:443/file"));
    TEST_ASSERT_TRUE(ota_release_cdn("https://objects.githubusercontent.com:443/file"));
    TEST_ASSERT_FALSE(ota_release_cdn("http://release-assets.githubusercontent.com:443/file"));
    TEST_ASSERT_FALSE(ota_release_cdn("https://release-assets.githubusercontent.com.example.org:443/file"));
    TEST_ASSERT_FALSE(ota_release_cdn("https://release-assets.githubusercontent.com:8080/file"));
}
