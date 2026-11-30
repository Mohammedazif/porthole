#include "files/apns.h"

#include <string.h>

bool ph_apns_token_valid(const char *token)
{
    size_t size = strlen(token);
    return size >= 2 && size <= PH_APNS_TOKEN_MAX && size % 2 == 0 &&
           strspn(token, "0123456789abcdef") == size;
}

#ifdef _WIN32
#include "core/log.h"
#include "core/upath.h"

#include <openssl/bn.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <winhttp.h>

static bool copy_setting(char *out, size_t capacity, const char *name)
{
    const char *value = getenv(name);
    if (!value || !value[0] || strlen(value) >= capacity)
        return false;
    memcpy(out, value, strlen(value) + 1);
    return true;
}

static bool apple_id(const char *id)
{
    return strlen(id) == 10 && strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == 10;
}

bool ph_apns_load(ph_apns *config)
{
    *config = (ph_apns){0};
    const char *environment = getenv("PORTHOLE_APNS_ENVIRONMENT");
    if (environment && strcmp(environment, "development") && strcmp(environment, "production"))
        return false;
    config->production = environment && !strcmp(environment, "production");
    return copy_setting(config->key_file, sizeof config->key_file, "PORTHOLE_APNS_KEY_FILE") &&
           copy_setting(config->team, sizeof config->team, "PORTHOLE_APNS_TEAM_ID") &&
           copy_setting(config->key_id, sizeof config->key_id, "PORTHOLE_APNS_KEY_ID") &&
           copy_setting(config->topic, sizeof config->topic, "PORTHOLE_APNS_TOPIC") &&
           apple_id(config->team) && apple_id(config->key_id) &&
           strspn(config->topic, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") ==
               strlen(config->topic);
}

static void base64_url(char *out, const unsigned char *data, int size)
{
    int count = EVP_EncodeBlock((unsigned char *)out, data, size);
    for (int i = 0; i < count; i++) {
        if (out[i] == '=' || out[i] == '\0') {
            out[i] = '\0';
            break;
        }
        if (out[i] == '+')
            out[i] = '-';
        if (out[i] == '/')
            out[i] = '_';
    }
}

static bool provider_token(const ph_apns *config, time_t now, char out[320])
{
    FILE *file = ph_fopen(config->key_file, "rb");
    if (!file)
        return false;
    EVP_PKEY *key = PEM_read_PrivateKey(file, NULL, NULL, NULL);
    fclose(file);
    if (!key || EVP_PKEY_base_id(key) != EVP_PKEY_EC || EVP_PKEY_bits(key) != 256) {
        EVP_PKEY_free(key);
        return false;
    }
    char json[96], header[132], claims[132], encoded[89];
    snprintf(json, sizeof json, "{\"alg\":\"ES256\",\"kid\":\"%s\"}", config->key_id);
    base64_url(header, (const unsigned char *)json, (int)strlen(json));
    snprintf(json, sizeof json, "{\"iss\":\"%s\",\"iat\":%lld}", config->team, (long long)now);
    base64_url(claims, (const unsigned char *)json, (int)strlen(json));
    snprintf(out, 320, "%s.%s", header, claims);

    EVP_MD_CTX *context = EVP_MD_CTX_new();
    unsigned char der[96], signature[64];
    size_t length = sizeof der;
    bool ok = context && EVP_DigestSignInit(context, NULL, EVP_sha256(), NULL, key) == 1 &&
              EVP_DigestSign(context, der, &length, (const unsigned char *)out, strlen(out)) == 1;
    EVP_MD_CTX_free(context);
    EVP_PKEY_free(key);
    if (!ok)
        return false;

    const unsigned char *cursor = der;
    ECDSA_SIG *value = d2i_ECDSA_SIG(NULL, &cursor, (long)length);
    ok = value && BN_bn2binpad(ECDSA_SIG_get0_r(value), signature, 32) == 32 &&
         BN_bn2binpad(ECDSA_SIG_get0_s(value), signature + 32, 32) == 32;
    ECDSA_SIG_free(value);
    if (!ok)
        return false;
    base64_url(encoded, signature, sizeof signature);
    size_t used = strlen(out);
    int written = snprintf(out + used, 320 - used, ".%s", encoded);
    return written > 0 && (size_t)written < 320 - used;
}

bool ph_apns_notify(const ph_apns *config, const char *token, const char *pc)
{
    if (!ph_apns_token_valid(token) || strlen(pc) != 64 ||
        strspn(pc, "0123456789abcdef") != 64)
        return false;
    time_t now = time(NULL);
    char bearer[320];
    if (!provider_token(config, now, bearer)) {
        PH_LOGW("file notification: could not sign the APNs request");
        return false;
    }
    char path[sizeof "/3/device/" + PH_APNS_TOKEN_MAX];
    snprintf(path, sizeof path, "/3/device/%s", token);
    char payload[320], headers[800];
    snprintf(payload, sizeof payload, "{\"aps\":{\"alert\":{\"title\":\"Files from your PC\","
             "\"body\":\"Open Porthole to receive them.\"},\"category\":\"porthole.file-offer\"},"
             "\"pc\":\"%s\"}", pc);
    snprintf(headers, sizeof headers, "Authorization: bearer %s\r\napns-topic: %s\r\n"
             "apns-push-type: alert\r\napns-priority: 10\r\napns-expiration: %lld\r\n"
             "apns-collapse-id: %s\r\nContent-Type: application/json\r\n",
             bearer, config->topic, (long long)now + 600, pc);
    wchar_t *wide_path = ph_wide(path), *wide_headers = ph_wide(headers);
    HINTERNET session = WinHttpOpen(L"Porthole", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    HINTERNET connection = NULL, request = NULL;
    DWORD status = 0, status_size = sizeof status, protocols = WINHTTP_PROTOCOL_FLAG_HTTP2;
    if (session && wide_path && wide_headers &&
        WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &protocols, sizeof protocols) &&
        WinHttpSetTimeouts(session, 3000, 3000, 3000, 3000)) {
        connection = WinHttpConnect(session, config->production ? L"api.push.apple.com" :
                                    L"api.sandbox.push.apple.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (connection)
            request = WinHttpOpenRequest(connection, L"POST", wide_path, NULL, NULL,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        DWORD size = (DWORD)strlen(payload), redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (request && WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect) &&
            WinHttpSendRequest(request, wide_headers, (DWORD)-1, payload, size, size, 0) &&
            WinHttpReceiveResponse(request, NULL))
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
    }
    if (request)
        WinHttpCloseHandle(request);
    if (connection)
        WinHttpCloseHandle(connection);
    if (session)
        WinHttpCloseHandle(session);
    free(wide_headers);
    free(wide_path);
    if (status != 200)
        PH_LOGW("file notification: APNs did not accept the request (HTTP %lu)", (unsigned long)status);
    return status == 200;
}
#else
bool ph_apns_load(ph_apns *config)
{
    *config = (ph_apns){0};
    return false;
}

bool ph_apns_notify(const ph_apns *config, const char *token, const char *pc)
{
    (void)config;
    (void)token;
    (void)pc;
    return false;
}
#endif
