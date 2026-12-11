// stateFiles_test — State manager FAT metadata index 的 host 測試。
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nc_state_files.h"

static void put(const char *path, const char *body)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fputs(body, f);
    fclose(f);
}

int main(void)
{
    const char *root = TEST_ROOT;
    char cmd0[256];
    snprintf(cmd0, sizeof(cmd0), "rm -rf %s && mkdir -p %s", root, root);
    assert(system(cmd0) == 0);
    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "mkdir -p %s/config %s/ui/pages %s/ui/fonts %s/pixel/effects "
             "%s/pixel/map %s/pixel/modes %s/tasks", root, root, root, root, root, root, root);
    assert(system(cmd) == 0);

    char p[256];
    snprintf(p, sizeof(p), "%s/config/a.json", root); put(p, "{}");
    snprintf(p, sizeof(p), "%s/ui/ui.json", root); put(p, "{}");
    snprintf(p, sizeof(p), "%s/ui/pages/p.json", root); put(p, "{}");
    snprintf(p, sizeof(p), "%s/ui/fonts/f.bin", root); put(p, "bin");
    snprintf(p, sizeof(p), "%s/pixel/registry.json", root); put(p, "{}");
    snprintf(p, sizeof(p), "%s/pixel/modes/m.json", root); put(p, "{\"id\":1,\"name\":\"m\"}");
    snprintf(p, sizeof(p), "%s/pixel/effects/e.nce", root); put(p, "NCE");
    snprintf(p, sizeof(p), "%s/tasks/t.nct", root); put(p, "NCT");

    assert(nc_state_files_boot() == ESP_OK);
    assert(nc_state_files_count() == 8);
    assert(nc_state_files_count_kind(NC_STATE_FILE_JSON) == 5);
    assert(nc_state_files_count_kind(NC_STATE_FILE_NCE) == 1);
    assert(nc_state_files_count_kind(NC_STATE_FILE_NCT) == 1);
    assert(nc_state_files_count_kind(NC_STATE_FILE_BIN) == 1);

    const uint32_t g0 = nc_state_files_gen();
    snprintf(p, sizeof(p), "%s/pixel/modes/n.json", root);
    put(p, "{\"id\":2,\"name\":\"n\"}");
    assert(nc_state_files_notify(p) == ESP_OK);
    assert(nc_state_files_count() == 9);
    assert(nc_state_files_gen() > g0);
    assert(nc_state_files_find(p) != NULL);

    snprintf(p, sizeof(p), "%s/tasks/t.nct", root);
    assert(unlink(p) == 0);
    assert(nc_state_files_notify(p) == ESP_OK);
    assert(nc_state_files_count() == 8);
    assert(nc_state_files_find(p) == NULL);

    snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
    assert(system(cmd) == 0);
    puts("stateFiles_test OK");
    return 0;
}
