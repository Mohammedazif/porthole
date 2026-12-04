#include "files/paired_phones.h"

#include "core/config.h"
#include "core/log.h"
#include "core/upath.h"

#include <openssl/evp.h>

bool ph_paired_phone_identity(const char *key, char out[65])
{
    static const char digits[] = "0123456789abcdef";
    unsigned char digest[32];
    unsigned length = 0;
    if (strlen(key) != 32 || strspn(key, digits) != 32 ||
        EVP_Digest(key, 32, digest, &length, EVP_sha256(), NULL) != 1 ||
        length != sizeof digest)
        return false;
    for (size_t i = 0; i < sizeof digest; i++) {
        out[2 * i] = digits[digest[i] >> 4];
        out[2 * i + 1] = digits[digest[i] & 15];
    }
    out[64] = 0;
    return true;
}

int ph_paired_phones_find(const ph_paired_phones *phones, const char *id)
{
    for (int i = 0; id && i < phones->count; i++)
        if (!strcmp(phones->items[i].id, id))
            return i;
    return -1;
}

bool ph_paired_phone_device_valid(const char *device)
{
    return device && strlen(device) == 32 && strspn(device, "0123456789abcdef") == 32;
}

int ph_paired_phones_find_device(const ph_paired_phones *phones, const char *device)
{
    if (!ph_paired_phone_device_valid(device))
        return -1;
    for (int i = 0; i < phones->count; i++)
        if (!strcmp(phones->items[i].device, device))
            return i;
    return -1;
}

int ph_paired_phones_find_forgotten(const ph_paired_phones *phones, const char *device)
{
    if (!ph_paired_phone_device_valid(device))
        return -1;
    for (int i = 0; i < phones->forgotten_count; i++)
        if (!strcmp(phones->forgotten[i].device, device))
            return i;
    return -1;
}

void ph_paired_phones_drop_forgotten(ph_paired_phones *phones, int index)
{
    if (index < 0 || index >= phones->forgotten_count)
        return;
    memmove(phones->forgotten + index, phones->forgotten + index + 1,
            (size_t)(phones->forgotten_count - index - 1) * sizeof phones->forgotten[0]);
    phones->forgotten_count--;
}

static void drop_note(ph_paired_phones *phones, int index)
{
    if (index < 0 || index >= phones->forgotten_count)
        return;
    if (phones->dropped_count < 2)
        memcpy(phones->dropped[phones->dropped_count++], phones->forgotten[index].id, 65);
    ph_paired_phones_drop_forgotten(phones, index);
}

void ph_paired_phones_remember_forgotten(ph_paired_phones *phones, const ph_paired_phone *phone)
{
    phones->dropped_count = 0;
    if (!phone || !ph_paired_phone_device_valid(phone->device))
        return;
    drop_note(phones, ph_paired_phones_find_forgotten(phones, phone->device));
    if (phones->forgotten_count == PH_FORGOTTEN_PHONE_LIMIT)
        drop_note(phones, 0); /* the oldest */
    ph_forgotten_phone *kept = &phones->forgotten[phones->forgotten_count++];
    memcpy(kept->id, phone->id, sizeof kept->id);
    memcpy(kept->device, phone->device, sizeof kept->device);
    memcpy(kept->remote, phone->remote, sizeof kept->remote);
    memcpy(kept->alias, phone->alias, sizeof kept->alias);
}

const ph_paired_phone *ph_paired_phones_selected(const ph_paired_phones *phones)
{
    return phones->selected >= 0 && phones->selected < phones->count
               ? &phones->items[phones->selected]
               : NULL;
}

bool ph_paired_phones_is_revoked(const ph_paired_phones *phones, const char *id)
{
    for (int i = 0; i < phones->revoked_count; i++)
        if (!strcmp(phones->revoked[i], id))
            return true;
    return false;
}

void ph_paired_phones_revoke(ph_paired_phones *phones, const char *id)
{
    if (ph_paired_phones_is_revoked(phones, id))
        return;
    if (phones->revoked_count == PH_REVOKED_PHONE_LIMIT) {
        memmove(phones->revoked, phones->revoked + 1,
                sizeof phones->revoked - sizeof phones->revoked[0]);
        phones->revoked_count--;
    }
    memcpy(phones->revoked[phones->revoked_count++], id, 65);
}

bool ph_paired_phones_save(const ph_paired_phones *phones)
{
    const ph_paired_phone *selected = ph_paired_phones_selected(phones);
    char data[8192];
    int n = snprintf(data, sizeof data, "PORTHOLE1 %s %s", selected ? selected->id : "-",
                     phones->last_connected[0] ? phones->last_connected : "-");
    for (int i = 0; i < phones->revoked_count; i++) {
        int used = snprintf(data + n, sizeof data - (size_t)n, "\nREVOKED %s", phones->revoked[i]);
        if (used < 0 || (size_t)used >= sizeof data - (size_t)n)
            return false;
        n += used;
    }
    for (int i = 0; i < phones->count; i++) {
        const ph_paired_phone *phone = &phones->items[i];
        int used = snprintf(data + n, sizeof data - (size_t)n, "\n%s\t%s\t%s\t%s",
                            phone->key, phone->seed, phone->remote, phone->alias);
        if (used < 0 || (size_t)used >= sizeof data - (size_t)n)
            return false;
        n += used;
    }
    /* Earlier versions skip these lines: their second field is no pairing seed. */
    for (int i = 0; i < phones->forgotten_count; i++) {
        const ph_forgotten_phone *f = &phones->forgotten[i];
        int used = snprintf(data + n, sizeof data - (size_t)n, "\nFORGOTTEN\t%s\t%s\t%s\t%s", f->id, f->device,
                            f->remote, f->alias);
        if (used < 0 || (size_t)used >= sizeof data - (size_t)n)
            return false;
        n += used;
    }
    /* After the phones, so loading finds them; earlier versions skip these lines. */
    for (int i = 0; i < phones->count; i++) {
        const ph_paired_phone *phone = &phones->items[i];
        if (!ph_paired_phone_device_valid(phone->device))
            continue;
        int used = snprintf(data + n, sizeof data - (size_t)n, "\nDEVICE %s %s", phone->id, phone->device);
        if (used < 0 || (size_t)used >= sizeof data - (size_t)n)
            return false;
        n += used;
    }
    if (!ph_config_write_line("companion-pairings", data))
        return false;
    for (int i = 0; i < phones->dropped_count; i++) {
        const char *id = phones->dropped[i];
        bool kept = ph_paired_phones_find(phones, id) >= 0;
        for (int j = 0; j < phones->forgotten_count && !kept; j++)
            kept = !strcmp(phones->forgotten[j].id, id);
        char name[64], path[1100];
        snprintf(name, sizeof name, "history-%.32s.bin", id);
        if (!kept && ph_config_path(name, path, sizeof path) && ph_path_exists(path) && ph_remove(path) == 0)
            PH_LOGI("photo pull: deleted the file history of an iPhone forgotten too long ago to come back");
    }
    return true;
}

static void migrate_legacy(ph_paired_phones *phones)
{
    char record[80], token[16] = "", code[16], key[33];
    if (!ph_config_read_line("pull-token", token, sizeof token) ||
        !ph_config_read_line("paired-credential", record, sizeof record) ||
        sscanf(record, "%8[0-9A-Fa-f] %32[0-9a-f]", code, key) != 2 || strcmp(token, code) ||
        strlen(code) != 8)
        return;
    ph_paired_phone *phone = &phones->items[0];
    if (!ph_paired_phone_identity(key, phone->id))
        return;
    memcpy(phone->key, key, 33);
    memcpy(phone->seed, code, 9);
    ph_config_read_line("companion-name", phone->alias, sizeof phone->alias);
    phone->alias[strcspn(phone->alias, "\t")] = 0;
    phones->count = 1;
    phones->selected = 0;
    memcpy(phones->last_connected, phone->id, sizeof phones->last_connected);
    ph_paired_phones_save(phones);
}

void ph_paired_phones_load(ph_paired_phones *phones)
{
    *phones = (ph_paired_phones){.selected = -1};
    char path[1100], line[256], selected[65] = "", last_connected[65] = "";
    if (!ph_config_path("companion-pairings", path, sizeof path))
        return;
    FILE *file = ph_fopen(path, "rb");
    if (!file) {
        if (!ph_path_exists(path))
            migrate_legacy(phones);
        return;
    }
    if (fgets(line, sizeof line, file) && !strncmp(line, "PORTHOLE1 ", 10)) {
        int fields = sscanf(line + 10, "%64s %64s", selected, last_connected);
        while (fgets(line, sizeof line, file)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!strncmp(line, "REVOKED ", 8)) {
                if (strlen(line + 8) == 64 && strspn(line + 8, "0123456789abcdef") == 64)
                    ph_paired_phones_revoke(phones, line + 8);
                continue;
            }
            if (!strncmp(line, "FORGOTTEN\t", 10)) {
                char *part[4] = {line + 10};
                for (int f = 1; f < 4 && part[f - 1]; f++) {
                    char *tab = strchr(part[f - 1], '\t');
                    part[f] = tab ? tab + 1 : NULL;
                    if (tab)
                        *tab = 0;
                }
                if (part[3] && phones->forgotten_count < PH_FORGOTTEN_PHONE_LIMIT && strlen(part[0]) == 64 &&
                    strspn(part[0], "0123456789abcdef") == 64 && ph_paired_phone_device_valid(part[1]) &&
                    strlen(part[2]) < sizeof phones->forgotten[0].remote &&
                    strlen(part[3]) < sizeof phones->forgotten[0].alias &&
                    ph_paired_phones_find_forgotten(phones, part[1]) < 0) {
                    ph_forgotten_phone *f = &phones->forgotten[phones->forgotten_count++];
                    memcpy(f->id, part[0], sizeof f->id);
                    memcpy(f->device, part[1], sizeof f->device);
                    snprintf(f->remote, sizeof f->remote, "%s", part[2]);
                    snprintf(f->alias, sizeof f->alias, "%s", part[3]);
                }
                continue;
            }
            if (!strncmp(line, "DEVICE ", 7)) {
                char id[65], device[33];
                int index = -1;
                if (sscanf(line + 7, "%64s %32s", id, device) == 2 && ph_paired_phone_device_valid(device) &&
                    (index = ph_paired_phones_find(phones, id)) >= 0 &&
                    ph_paired_phones_find_device(phones, device) < 0)
                    memcpy(phones->items[index].device, device, sizeof device);
                continue;
            }
            if (phones->count == PH_PAIRED_PHONE_LIMIT)
                continue;
            char *seed = strchr(line, '\t');
            char *remote = seed ? strchr(seed + 1, '\t') : NULL;
            char *alias = remote ? strchr(remote + 1, '\t') : NULL;
            if (!alias)
                continue;
            *seed++ = *remote++ = *alias++ = 0;
            ph_paired_phone *phone = &phones->items[phones->count];
            if (strlen(seed) != 8 || strspn(seed, "0123456789abcdefABCDEF") != 8 ||
                strlen(remote) >= sizeof phone->remote || strlen(alias) >= sizeof phone->alias ||
                !ph_paired_phone_identity(line, phone->id) ||
                ph_paired_phones_find(phones, phone->id) >= 0 ||
                ph_paired_phones_is_revoked(phones, phone->id))
                continue;
            memcpy(phone->key, line, sizeof phone->key);
            memcpy(phone->seed, seed, sizeof phone->seed);
            snprintf(phone->remote, sizeof phone->remote, "%s", remote);
            snprintf(phone->alias, sizeof phone->alias, "%s", alias);
            phones->count++;
        }
        phones->selected = ph_paired_phones_find(phones, selected);
        /* Older registries only stored the selected iPhone. */
        const char *last = fields >= 2 ? last_connected : selected;
        if (ph_paired_phones_find(phones, last) >= 0)
            snprintf(phones->last_connected, sizeof phones->last_connected, "%s", last);
    }
    fclose(file);
}
