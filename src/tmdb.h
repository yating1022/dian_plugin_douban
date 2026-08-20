#ifndef DIAN115_TMDB_H
#define DIAN115_TMDB_H

#include "plugin.h"

/* 解析结果: TMDB id + media_type */
typedef struct {
    int32_t tmdb_id;
    int media_type_movie;   /* 1=movie, 0=tv */
} TmdbResolved;

/* 通过标题(可选年份)解析 TMDB id。
 *   api_key: TMDB v3 key
 *   先搜 movie, 若未命中再搜 tv。
 * 返回 0 成功 (resolved 有效), -1 失败/未命中。 */
int tmdb_resolve(const char *api_key, const char *title, const char *year, TmdbResolved *out);

#endif /* DIAN115_TMDB_H */
