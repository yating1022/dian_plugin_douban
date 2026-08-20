#ifndef DIAN115_SYNC_H
#define DIAN115_SYNC_H

#include "plugin.h"

/* 一次同步的汇总 */
typedef struct {
    int32_t users_checked;
    int32_t items_seen;
    int32_t items_subscribed;
    int32_t items_skipped;   /* 已存在/去重 */
    int32_t items_failed;    /* TMDB 解析失败/订阅失败 */
} SyncSummary;

/* 执行完整同步。返回 0 成功 (不保证有订阅), -1 配置无效/重大失败。 */
int sync_run(SyncSummary *out);

/* 配置访问 (进程级缓存, config_load 填充) */
const PluginConfig *sync_get_config(void);
void sync_reload_config(void);

#endif /* DIAN115_SYNC_H */
