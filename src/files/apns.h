#ifndef PORTHOLE_APNS_H
#define PORTHOLE_APNS_H

#include <stdbool.h>

enum { PH_APNS_TOKEN_MAX = 256 };

typedef struct ph_apns {
    char key_file[1024], team[11], key_id[11], topic[128];
    bool production;
} ph_apns;

bool ph_apns_load(ph_apns *config);
bool ph_apns_token_valid(const char *token);
bool ph_apns_notify(const ph_apns *config, const char *token, const char *pc);

#endif
