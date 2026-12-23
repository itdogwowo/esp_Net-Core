// nc_ui_watch：FAT 圖層 stamp 比較的 host 回歸測試（唔需要 IDF／板）。
// 重點：theme 同 icons 各自一個 stamp；一個檔有變唔會令另一個圖層「有變」；
// 同一個壞版本 store 咗之後唔會再觸發，直到 mtime／size／存在性再變。
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "nc_ui_watch.h"

static nc_ui_file_stamp_t stamp(bool present, uint32_t mtime, long size)
{
    nc_ui_file_stamp_t s = {0};
    s.present = present;
    s.mtime = mtime;
    s.size = size;
    return s;
}

int main(void)
{
    nc_ui_file_stamp_t theme_seen = {0};
    nc_ui_file_stamp_t icons_seen = {0};
    const nc_ui_file_stamp_t theme = stamp(true, 100u, 873);
    const nc_ui_file_stamp_t icons = stamp(true, 200u, 1045);

    // 未有檔 → 未出現：唔算有變。
    nc_ui_file_stamp_t absent = {0};
    assert(!nc_ui_stamp_changed(&theme_seen, &absent));
    assert(!nc_ui_stamp_changed(&icons_seen, &absent));

    // 首次出現 → 有變；store 之後同版本唔再算有變。
    assert(nc_ui_stamp_changed(&theme_seen, &theme));
    nc_ui_stamp_store(&theme_seen, &theme);
    assert(!nc_ui_stamp_changed(&theme_seen, &theme));
    assert(nc_ui_stamp_changed(&icons_seen, &icons));
    nc_ui_stamp_store(&icons_seen, &icons);
    assert(!nc_ui_stamp_changed(&icons_seen, &icons));

    // 之前共用一個 stat：icons 的 mtime／size 被當成 theme 的值 = 每秒假有變。
    // 獨立 stamp 後，icons 點變都唔會令未變的 theme 觸發。
    assert(!nc_ui_stamp_changed(&theme_seen, &theme));
    const nc_ui_file_stamp_t icons_mtime_changed = stamp(true, 201u, 1045);
    assert(nc_ui_stamp_changed(&icons_seen, &icons_mtime_changed));

    // size 變（mtime 相同）都要觸發；壞版本 store 咗一樣唔會重試。
    const nc_ui_file_stamp_t icons_bad = stamp(true, 201u, 999);
    assert(nc_ui_stamp_changed(&icons_seen, &icons_bad));
    nc_ui_stamp_store(&icons_seen, &icons_bad);
    assert(!nc_ui_stamp_changed(&icons_seen, &icons_bad));

    // 刪檔 → 有變；store 未出現狀態後再次消失 → 唔再重複。
    assert(nc_ui_stamp_changed(&theme_seen, &absent));
    nc_ui_stamp_store(&theme_seen, &absent);
    assert(!nc_ui_stamp_changed(&theme_seen, &absent));
    // 舊版檔案再出現（mtime 同以前一樣）都要當有變。
    assert(nc_ui_stamp_changed(&theme_seen, &theme));

    puts("uiWatch_test: PASS");
    return 0;
}
