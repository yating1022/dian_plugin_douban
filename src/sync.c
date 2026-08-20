/*
 * sync.c — 核心同步循环。
 *
 * 对每个启用的 userid:
 *   1. 构建豆瓣想看页 URL: https://movie.douban.com/people/{userid}/wish
 *   2. 分页抓取 (每页 15 条, ?start={off}&sort=time, 页数取 data-total-page)
 *   3. douban_scan_items 解析 HTML 条目
 *   4. 提取 doubanid (从 link)
 *   5. 去重 (KV history + 内存集合)
 *   6. tmdb_resolve 解析 TMDB id (先 movie 后 tv)
 *   7. 类型过滤 (按 config.media_types)
 *   8. subscribe_get_profile + subscribe_create
 *   9. 记录 doubanid 到 history
 */
#include "plugin.h"
#include "buf.h"
#include "config.h"
#include "kv.h"
#include "net.h"
#include "douban.h"
#include "tmdb.h"
#include "subscribe.h"
#include "sync.h"
#include "json.h"

/* 豆瓣请求头: 带 UA+Referer 降低被反爬拦截概率;
 * cookie 是 host 黑名单头, 永不发送 (想看页公开, 也不需要)。 */
#define DOUBAN_UA "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36"
static const char DOUBAN_HEADERS[] =
    "{\"user-agent\":\"" DOUBAN_UA "\",\"referer\":\"https://movie.douban.com/\"}";

/* 内存中的已处理 doubanid 集合 (本轮去重) + 历史记录 */
typedef struct {
    char doubanid[32];
    char title[PLUGIN_MAX_TITLE_LEN];
    int32_t tmdb_id;
    char media_type[8];   /* "movie" / "tv" */
    char status[16];      /* "subscribed" / "skipped" / "failed" */
    int64_t ts;
} HistoryItem;

typedef struct {
    HistoryItem items[PLUGIN_MAX_HISTORY];
    int count;
} IdSet;

static int idset_contains(IdSet *s, const char *id) {
    for (int i = 0; i < s->count; i++) {
        if (str_cmp(s->items[i].doubanid, id) == 0) return 1;
    }
    return 0;
}

static void idset_add(IdSet *s, const HistoryItem *it) {
    if (s->count >= PLUGIN_MAX_HISTORY) return;
    mem_cpy(&s->items[s->count], it, sizeof(HistoryItem));
    s->count++;
}

/* 全局配置 (进程级缓存, config_load 填充) */
static PluginConfig g_cfg;
static int g_cfg_loaded = 0;

const PluginConfig *sync_get_config(void) {
    if (!g_cfg_loaded) {
        config_load(&g_cfg);
        g_cfg_loaded = 1;
    }
    return &g_cfg;
}

/* 重新加载配置 (保存后调用) */
void sync_reload_config(void) {
    config_load(&g_cfg);
    g_cfg_loaded = 1;
}

/* 提取 doubanid: 从 "https://movie.douban.com/subject/123456/" 提取 123456 */
static int extract_doubanid(const char *link, size_t link_len, char *out, size_t cap) {
    /* 找 subject/ 后的数字 */
    const char *p = link;
    const char *end = link + link_len;
    const char *subj = str_find(link, "subject/");
    if (subj && subj < end) {
        p = subj + 8;
    } else {
        /* 退化: 取第一串数字 */
        p = link;
        while (p < end && !(*p >= '0' && *p <= '9')) p++;
    }
    size_t o = 0;
    while (p < end && *p >= '0' && *p <= '9' && o < cap - 1) {
        out[o++] = *p++;
    }
    out[o] = '\0';
    return o > 0;
}

/* 从 pubDate 提取年份 (RFC822: "Wed, 20 Aug 2025 12:00:00 GMT") */
static int extract_year(const char *pub, size_t len, char *out, size_t cap) {
    /* 找 4 位年份 */
    for (size_t i = 0; i + 3 < len; i++) {
        if (pub[i] >= '0' && pub[i] <= '9' &&
            pub[i+1] >= '0' && pub[i+1] <= '9' &&
            pub[i+2] >= '0' && pub[i+2] <= '9' &&
            pub[i+3] >= '0' && pub[i+3] <= '9') {
            int y = (pub[i]-'0')*1000 + (pub[i+1]-'0')*100 + (pub[i+2]-'0')*10 + (pub[i+3]-'0');
            if (y >= 1900 && y <= 2100 && cap > 4) {
                mem_cpy(out, pub + i, 4);
                out[4] = '\0';
                return 1;
            }
        }
    }
    return 0;
}

/* 构造一个历史记录条目 */
static void make_history_item(HistoryItem *it, const char *doubanid, const char *title,
                              int32_t tmdb_id, const char *media_type, const char *status) {
    mem_set(it, 0, sizeof(*it));
    size_t n = str_len(doubanid);
    if (n >= sizeof(it->doubanid)) n = sizeof(it->doubanid) - 1;
    mem_cpy(it->doubanid, doubanid, n);
    it->doubanid[n] = '\0';
    n = str_len(title);
    if (n >= sizeof(it->title)) n = sizeof(it->title) - 1;
    mem_cpy(it->title, title, n);
    it->title[n] = '\0';
    it->tmdb_id = tmdb_id;
    if (media_type) {
        n = str_len(media_type);
        if (n >= sizeof(it->media_type)) n = sizeof(it->media_type) - 1;
        mem_cpy(it->media_type, media_type, n);
        it->media_type[n] = '\0';
    }
    if (status) {
        n = str_len(status);
        if (n >= sizeof(it->status)) n = sizeof(it->status) - 1;
        mem_cpy(it->status, status, n);
        it->status[n] = '\0';
    }
}

/* 条目回调上下文 */
typedef struct {
    IdSet *history;
    SyncSummary *summary;
    const PluginConfig *cfg;
    int stop;
    int user_items;      /* 本用户已见条数 (分页循环用) */
} ItemCtx;

static int on_item(void *vctx,
                   const char *title, size_t title_len,
                   const char *link, size_t link_len,
                   const char *desc, size_t desc_len,
                   const char *pubdate, size_t pubdate_len) {
    ItemCtx *ctx = (ItemCtx *)vctx;
    (void)desc; (void)desc_len; (void)pubdate_len;
    ctx->summary->items_seen++;
    ctx->user_items++;

    if (title_len == 0 || title_len >= PLUGIN_MAX_TITLE_LEN) {
        ctx->summary->items_skipped++;
        return 1;
    }
    char title_buf[PLUGIN_MAX_TITLE_LEN];
    mem_cpy(title_buf, title, title_len);   /* title 是回调参数 */
    title_buf[title_len] = '\0';

    char doubanid[32];
    if (!extract_doubanid(link, link_len, doubanid, sizeof(doubanid))) {
        ctx->summary->items_skipped++;
        return 1;
    }
    /* 去重 */
    if (idset_contains(ctx->history, doubanid)) {
        ctx->summary->items_skipped++;
        return 1;
    }

    /* 年份 */
    char year[8] = "";
    extract_year(pubdate, pubdate_len, year, sizeof(year));

    /* TMDB 解析 */
    TmdbResolved res;
    if (tmdb_resolve(ctx->cfg->tmdb_api_key, title_buf, year[0] ? year : NULL, &res) != 0) {
        ctx->summary->items_failed++;
        HistoryItem it;
        make_history_item(&it, doubanid, title_buf, 0, "", "failed");
        idset_add(ctx->history, &it);  /* 避免反复尝试同一失败条目 */
        return 1;
    }

    /* 类型过滤 */
    if (res.media_type_movie && !ctx->cfg->media_types_movie) {
        ctx->summary->items_skipped++;
        return 1;
    }
    if (!res.media_type_movie && !ctx->cfg->media_types_tv) {
        ctx->summary->items_skipped++;
        return 1;
    }
    const char *mt = res.media_type_movie ? "movie" : "tv";

    /* 取 profile 并订阅 */
    char prof[64];
    int engine_pt = 0;
    if (subscribe_get_profile(mt, prof, sizeof(prof), &engine_pt) != 0) {
        ctx->summary->items_failed++;
        return 1;
    }
    SubscribeResult sr;
    if (subscribe_create(prof, engine_pt, res.tmdb_id, mt, doubanid, &sr) != 0) {
        ctx->summary->items_failed++;
        HistoryItem it;
        make_history_item(&it, doubanid, title_buf, res.tmdb_id, mt, "failed");
        idset_add(ctx->history, &it);
        return 1;
    }
    ctx->summary->items_subscribed++;
    plog(LOG_INFO, "subscribed: %s (DB:%s TMDB:%d %s)", title_buf, doubanid, res.tmdb_id, mt);

    /* 记录历史 */
    HistoryItem it;
    make_history_item(&it, doubanid, title_buf, res.tmdb_id, mt, "subscribed");
    idset_add(ctx->history, &it);
    return 1;
}

/* 把 IdSet 序列化为 JSON 对象数组写入 buf */
static void idset_to_json(IdSet *s, Buf *b) {
    buf_puts(b, "[");
    for (int i = 0; i < s->count; i++) {
        if (i > 0) buf_puts(b, ",");
        HistoryItem *it = &s->items[i];
        buf_puts(b, "{\"doubanid\":");
        buf_put_json_str(b, it->doubanid);
        buf_puts(b, ",\"title\":");
        buf_put_json_str(b, it->title);
        buf_puts(b, ",\"tmdb_id\":");
        buf_put_i64(b, it->tmdb_id);
        buf_puts(b, ",\"media_type\":");
        buf_put_json_str(b, it->media_type);
        buf_puts(b, ",\"status\":");
        buf_put_json_str(b, it->status);
        buf_puts(b, "}");
    }
    buf_puts(b, "]");
}

/* 从 KV 加载 history 到 IdSet (兼容旧版纯字符串数组) */
static void history_load(IdSet *s) {
    s->count = 0;
    const char *raw; size_t raw_len;
    if (kv_get_history(&raw, &raw_len) != 0) return;
    int root = json_parse(raw, raw_len);
    if (root < 0 || !json_is_array(root)) return;
    int len = json_arr_len(root);
    for (int i = 0; i < len && s->count < PLUGIN_MAX_HISTORY; i++) {
        int it = json_arr_get(root, i);
        if (it < 0) continue;
        HistoryItem rec;
        const char *str; size_t sl;
        if (json_is_object(it)) {
            /* 新格式对象 */
            mem_set(&rec, 0, sizeof(rec));
            int dn = json_obj_gets(it, "doubanid");
            if (dn >= 0 && json_get_str(dn, &str, &sl) && sl > 0 && sl < sizeof(rec.doubanid)) {
                mem_cpy(rec.doubanid, str, sl);
                rec.doubanid[sl] = '\0';
            }
            int tn = json_obj_gets(it, "title");
            if (tn >= 0 && json_get_str(tn, &str, &sl) && sl < sizeof(rec.title)) {
                mem_cpy(rec.title, str, sl);
                rec.title[sl] = '\0';
            }
            int idn = json_obj_gets(it, "tmdb_id");
            if (idn >= 0) json_get_int(idn, &rec.tmdb_id);
            int mn = json_obj_gets(it, "media_type");
            if (mn >= 0 && json_get_str(mn, &str, &sl) && sl < sizeof(rec.media_type)) {
                mem_cpy(rec.media_type, str, sl);
                rec.media_type[sl] = '\0';
            }
            int st = json_obj_gets(it, "status");
            if (st >= 0 && json_get_str(st, &str, &sl) && sl < sizeof(rec.status)) {
                mem_cpy(rec.status, str, sl);
                rec.status[sl] = '\0';
            }
            if (rec.doubanid[0]) {
                mem_cpy(&s->items[s->count], &rec, sizeof(rec));
                s->count++;
            }
        } else if (json_get_str(it, &str, &sl) && sl > 0 && sl < 32) {
            /* 旧格式: 纯 doubanid 字符串 */
            HistoryItem rec;
            mem_set(&rec, 0, sizeof(rec));
            mem_cpy(rec.doubanid, str, sl);
            rec.doubanid[sl] = '\0';
            mem_cpy(rec.status, "subscribed", 11);
            mem_cpy(&s->items[s->count], &rec, sizeof(rec));
            s->count++;
        }
    }
}

/* 抓取豆瓣想看页的一页并解析; page 为 0 起始页码。
 * out_total_pages 非空且 page==0 时写入 data-total-page (缺失则 1)。
 * 返回该页解析到的条数 (on_item 收到的), 失败返回 -1。 */
static int fetch_page(const char *base, int page, int *out_total_pages,
                      IdSet *history, SyncSummary *out, const PluginConfig *cfg) {
    char url[640];
    Buf b;
    buf_init(&b, url, sizeof(url));
    buf_puts(&b, base);
    buf_puts(&b, "?start=");
    char off[24];
    i64_to_str((int64_t)((int64_t)page * DOUBAN_ITEM_PER_PAGE), off, sizeof(off));
    buf_puts(&b, off);
    buf_puts(&b, "&sort=time");
    if (!buf_ok(&b)) {
        plog(LOG_WARN, "sync: page %d url overflow", page);
        return -1;
    }

    plog(LOG_INFO, "sync: fetching %s", url);

    NetResult nr;
    if (net_get(url, DOUBAN_HEADERS, NET_TIMEOUT_MS, NET_MAX_RESPONSE_BYTES, &nr) != 0) {
        plog(LOG_WARN, "sync: page %d fetch fail", page);
        return -1;
    }
    if (nr.status != 200 || !nr.body || nr.body_len == 0) {
        plog(LOG_WARN, "sync: page %d http %d", page, nr.status);
        net_result_free(&nr);
        return -1;
    }

    if (out_total_pages && page == 0) {
        *out_total_pages = douban_total_pages(nr.body, nr.body_len);
    }
    ItemCtx ctx;
    ctx.history = history;
    ctx.summary = out;
    ctx.cfg = cfg;
    ctx.stop = 0;
    ctx.user_items = 0;
    douban_scan_items(nr.body, nr.body_len, on_item, &ctx);
    net_result_free(&nr);
    return ctx.user_items;
}

int sync_run(SyncSummary *out) {
    mem_set(out, 0, sizeof(*out));
    const PluginConfig *cfg = sync_get_config();
    if (!cfg->enabled) {
        plog(LOG_INFO, "sync: disabled");
        return 0;
    }
    if (!cfg->userids[0]) {
        plog(LOG_WARN, "sync: no userids configured");
        return 0;
    }

    /* 加载历史 (静态, 避免大数组占用 64KB 栈帧) */
    static IdSet history;
    history_load(&history);

    /* 逐用户处理 */
    const char *p = cfg->userids;
    while (*p) {
        while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *line_start = p;
        while (*p && *p != '\n') p++;
        size_t ulen = (size_t)(p - line_start);
        char user[128];
        size_t n = ulen < sizeof(user) - 1 ? ulen : sizeof(user) - 1;
        mem_cpy(user, line_start, n);
        user[n] = '\0';
        str_trim(user);
        if (*p == '\n') p++;

        if (!user[0]) continue;
        out->users_checked++;

        /* 构建豆瓣想看页基础 URL (保留 url_encode 以兼容非数字用户名) */
        char base[512];
        Buf b;
        buf_init(&b, base, sizeof(base));
        buf_puts(&b, "https://movie.douban.com/people/");
        static char enc_user[256];
        url_encode(user, enc_user, sizeof(enc_user));
        buf_puts(&b, enc_user);
        buf_puts(&b, "/wish");
        if (!buf_ok(&b)) continue;

        /* 第 0 页 + 分页 (页数来自 data-total-page, 缺失则单页) */
        int total_pages = 1;
        int seen0 = fetch_page(base, 0, &total_pages, &history, out, cfg);
        if (seen0 < 0) {
            plog(LOG_WARN, "sync: user %s page0 fail", user);
            continue;
        }
        if (total_pages > DOUBAN_MAX_PAGES) total_pages = DOUBAN_MAX_PAGES;

        int user_items = seen0;
        for (int page = 1; page < total_pages && user_items < PLUGIN_MAX_ITEMS_PER_USER; page++) {
            int dummy = 0;
            int n = fetch_page(base, page, &dummy, &history, out, cfg);
            if (n < 0) break;               /* 后续页失败: 停止, 保底已处理的页 */
            user_items += n;
        }
    }

    /* 保存历史 (KV) */
    static char hist_json[PLUGIN_MAX_RESPONSE_BYTES];
    Buf hb;
    buf_init(&hb, hist_json, sizeof(hist_json));
    idset_to_json(&history, &hb);
    if (buf_ok(&hb)) {
        kv_put_history(hist_json);
    }

    plog(LOG_INFO, "sync done: seen=%d sub=%d skip=%d fail=%d",
         out->items_seen, out->items_subscribed, out->items_skipped, out->items_failed);
    return 0;
}
