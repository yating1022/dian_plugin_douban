#ifndef DIAN115_SUBSCRIBE_H
#define DIAN115_SUBSCRIBE_H

#include "plugin.h"

/* 订阅创建结果 */
typedef struct {
    int created;      /* 1=成功 (202/200/201) */
    int status;       /* HTTP 状态 */
    char job_ref[64]; /* 若为 job 形式 */
} SubscribeResult;

/* 获取第一个可用 profile_ref (按 media_type 匹配优先)。
 * 返回 0 成功 (out_ref 填充), -1 无可用。 */
int subscribe_get_profile(const char *media_type, char *out_ref, size_t cap, int *out_engine_pt);

/* 创建订阅。
 *   profile_ref: 来自 subscribe_get_profile
 *   engine_pt: 1=pt, 0=aggregate
 *   tmdb_id / media_type / doubanid (用于幂等键)
 * 返回 0 成功。 */
int subscribe_create(const char *profile_ref, int engine_pt,
                     int32_t tmdb_id, const char *media_type,
                     const char *doubanid, SubscribeResult *out);

#endif /* DIAN115_SUBSCRIBE_H */
