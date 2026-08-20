#ifndef DIAN115_CONFIG_H
#define DIAN115_CONFIG_H

#include "plugin.h"

#define CFG_USERIDS_MAX  2048
#define CFG_TMDBKEY_MAX  256

typedef struct {
    char userids[CFG_USERIDS_MAX];      /* 换行分隔的多个用户 */
    char tmdb_api_key[CFG_TMDBKEY_MAX];
    int media_types_movie;              /* 是否订阅电影 */
    int media_types_tv;                 /* 是否订阅剧集 */
    int enabled;                        /* 是否启用自动订阅 */
} PluginConfig;

/* 默认配置 */
void config_set_defaults(PluginConfig *c);

/* 从 KV 加载 (若 KV 无数据则用默认并写回)。返回 0 失败。 */
int config_load(PluginConfig *c);

/* 保存到 KV */
int config_save(const PluginConfig *c);

/* 校验; 返回 0 无效, 并在 err 写错误信息 */
int config_validate(const PluginConfig *c, char *err, size_t err_cap);

#endif /* DIAN115_CONFIG_H */
