/*
 * tmdb.c — 豆瓣标题 → TMDB id 解析。
 *
 * 直连 TMDB API (v3 api_key query):
 *   GET https://api.themoviedb.org/3/search/movie?api_key=KEY&query=TITLE&year=YEAR&language=zh-CN
 *   GET https://api.themoviedb.org/3/search/tv?api_key=KEY&query=TITLE&first_air_date_year=YEAR&language=zh-CN
 * 取 results[0].id。
 */
#include "plugin.h"
#include "buf.h"
#include "tmdb.h"
#include "net.h"
#include "json.h"

int net_get(const char *url, const char *headers_json, int32_t timeout_ms, int32_t max_bytes, NetResult *out);

/* 单次搜索; is_movie 决定端点。命中返回 tmdb id (>=1), 否则返回 0。 */
static int tmdb_search(const char *api_key, const char *title, const char *year, int is_movie, int32_t *out_id) {
    static char url[1024];
    Buf b;
    buf_init(&b, url, sizeof(url));

    buf_puts(&b, is_movie
        ? "https://api.themoviedb.org/3/search/movie?api_key="
        : "https://api.themoviedb.org/3/search/tv?api_key=");
    buf_puts(&b, api_key);
    buf_puts(&b, "&query=");
    /* URL 编码标题 */
    static char enc_title[512];
    url_encode(title, enc_title, sizeof(enc_title));
    buf_puts(&b, enc_title);
    if (year && year[0]) {
        buf_puts(&b, is_movie ? "&year=" : "&first_air_date_year=");
        buf_puts(&b, year);
    }
    buf_puts(&b, "&language=zh-CN");
    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "tmdb_search: url overflow");
        return -1;
    }

    NetResult nr;
    if (net_get(url, NULL, NET_TIMEOUT_MS, NET_MAX_RESPONSE_BYTES, &nr) != 0) {
        plog(LOG_WARN, "tmdb_search: network fail (%s)", is_movie ? "movie" : "tv");
        return -1;
    }
    if (nr.status != 200 || !nr.body || nr.body_len == 0) {
        plog(LOG_WARN, "tmdb_search: http %d", nr.status);
        net_result_free(&nr);
        return -1;
    }

    int root = json_parse(nr.body, nr.body_len);
    if (root < 0) {
        plog(LOG_WARN, "tmdb_search: unparsable");
        net_result_free(&nr);
        return -1;
    }
    int results = json_obj_gets(root, "results");
    if (results < 0 || !json_is_array(results) || json_arr_len(results) == 0) {
        net_result_free(&nr);
        return 0;  /* 无结果 */
    }
    int first = json_arr_get(results, 0);
    if (first < 0) {
        net_result_free(&nr);
        return 0;
    }
    int id_node = json_obj_gets(first, "id");
    int32_t id = 0;
    if (id_node >= 0) json_get_int(id_node, &id);
    net_result_free(&nr);
    if (id > 0) {
        *out_id = id;
        return 1;
    }
    return 0;
}

int tmdb_resolve(const char *api_key, const char *title, const char *year, TmdbResolved *out) {
    if (!api_key || !api_key[0] || !title || !title[0]) return -1;
    int32_t id = 0;
    int rc = tmdb_search(api_key, title, year, 1, &id);
    if (rc == 1 && id > 0) {
        out->tmdb_id = id;
        out->media_type_movie = 1;
        plog(LOG_INFO, "tmdb_resolve: movie id=%d for '%s'", id, title);
        return 0;
    }
    /* tv 兜底 */
    rc = tmdb_search(api_key, title, year, 0, &id);
    if (rc == 1 && id > 0) {
        out->tmdb_id = id;
        out->media_type_movie = 0;
        plog(LOG_INFO, "tmdb_resolve: tv id=%d for '%s'", id, title);
        return 0;
    }
    plog(LOG_WARN, "tmdb_resolve: unresolved '%s'", title);
    return -1;
}
