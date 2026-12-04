/* Forgotten iPhones: the notes kept to bring one back, and what happens to
 * their file history once a note is dropped. */
#include "core/config.h"
#include "core/upath.h"
#include "files/paired_phones.h"
#include "temp_path.h"

#include <SDL.h> /* Windows: main is SDL_main */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static void make_phone(ph_paired_phone *phone, int n)
{
    memset(phone, 0, sizeof *phone);
    snprintf(phone->key, sizeof phone->key, "%032x", n + 1);
    CHECK(ph_paired_phone_identity(phone->key, phone->id));
    snprintf(phone->device, sizeof phone->device, "%032x", 0x1000 + n);
    snprintf(phone->alias, sizeof phone->alias, "Phone %d", n);
}

static void history_path(const char *id, char *path, size_t cap)
{
    char name[64];
    snprintf(name, sizeof name, "history-%.32s.bin", id);
    CHECK(ph_config_path(name, path, cap));
}

static void write_history(const char *id)
{
    char path[1100];
    history_path(id, path, sizeof path);
    FILE *file = ph_fopen(path, "wb");
    CHECK(file && fputs("history", file) >= 0 && fclose(file) == 0);
}

static bool has_history(const char *id)
{
    char path[1100];
    history_path(id, path, sizeof path);
    return ph_path_exists(path);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char dir[1024];
    CHECK(ph_test_temp_dir(dir, sizeof dir));
#ifdef _WIN32
    _putenv_s("APPDATA", dir);
#else
    setenv("XDG_CONFIG_HOME", dir, 1);
#endif

    enum { count = PH_FORGOTTEN_PHONE_LIMIT + 1 };
    ph_paired_phone phones[count];
    ph_paired_phones list = {.selected = -1};
    for (int i = 0; i < count; i++) {
        make_phone(&phones[i], i);
        write_history(phones[i].id);
    }

    /* Forgetting up to the limit keeps every note and every history. */
    for (int i = 0; i < PH_FORGOTTEN_PHONE_LIMIT; i++) {
        ph_paired_phones_remember_forgotten(&list, &phones[i]);
        CHECK(ph_paired_phones_save(&list));
    }
    CHECK(list.forgotten_count == PH_FORGOTTEN_PHONE_LIMIT);
    for (int i = 0; i < count; i++)
        CHECK(has_history(phones[i].id));

    /* One more: the oldest note goes, and with it the history nothing can
     * bring back. The newest is kept. */
    ph_paired_phones_remember_forgotten(&list, &phones[PH_FORGOTTEN_PHONE_LIMIT]);
    CHECK(list.forgotten_count == PH_FORGOTTEN_PHONE_LIMIT);
    CHECK(ph_paired_phones_find_forgotten(&list, phones[0].device) < 0);
    CHECK(ph_paired_phones_find_forgotten(&list, phones[PH_FORGOTTEN_PHONE_LIMIT].device) >= 0);
    CHECK(has_history(phones[0].id)); /* only once the list is saved */
    CHECK(ph_paired_phones_save(&list));
    CHECK(!has_history(phones[0].id));
    for (int i = 1; i < count; i++)
        CHECK(has_history(phones[i].id));

    /* The notes survive a restart; the dropped one stays gone. */
    ph_paired_phones loaded;
    ph_paired_phones_load(&loaded);
    CHECK(loaded.forgotten_count == PH_FORGOTTEN_PHONE_LIMIT && loaded.dropped_count == 0);
    CHECK(ph_paired_phones_find_forgotten(&loaded, phones[0].device) < 0);
    CHECK(ph_paired_phones_find_forgotten(&loaded, phones[1].device) >= 0);

    /* A note used to bring an iPhone back is not "dropped": its history stays. */
    ph_paired_phones_drop_forgotten(&loaded, ph_paired_phones_find_forgotten(&loaded, phones[1].device));
    CHECK(ph_paired_phones_save(&loaded));
    CHECK(has_history(phones[1].id));

    /* A dropped history that belongs to a paired iPhone again is kept. */
    ph_paired_phones again = loaded;
    again.items[again.count++] = phones[2];
    ph_paired_phones_remember_forgotten(&again, &phones[1]);
    for (int i = 0; i < PH_FORGOTTEN_PHONE_LIMIT; i++) {
        ph_paired_phone extra;
        make_phone(&extra, 100 + i);
        ph_paired_phones_remember_forgotten(&again, &extra);
        CHECK(ph_paired_phones_save(&again));
    }
    CHECK(ph_paired_phones_find_forgotten(&again, phones[2].device) < 0);
    CHECK(has_history(phones[2].id));

    puts("paired phones: forgotten notes and their history passed");
    return 0;
}
