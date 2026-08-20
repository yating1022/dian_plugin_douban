/*
 * config.c — 配置加载/校验/保存 (经 KV)。
 *
 * 配置以 JSON 对象存于 KV key "doubanwish_config":
 *   {
 *     "userids": "123456\nalice",
 *     "tmdb_api_key": "...",
 *     "media_types": ["movie","tv"],
 *     "enabled": true
 *   }
 */
#include "plugin.h"
#include "buf.h"
#include "config.h"
#include "kv.h"
#include "json.h"

void config_set_defaults(PluginConfig *c) {
    c->userids[0] = '\0';
    c->tmdb_api_key[0] = '\0';
    c->media_types_movie = 1;
    c->media_types_tv = 1;
    c->enabled = 1;
}

/* 从解析后的 config JSON 对象填充 */
static void config_apply_json(PluginConfig *c, int cfg_node) {
    const char *s; size_t sl;
    /* userids (多行, 需反转义 \n) */
    int n = json_obj_gets(cfg_node, "userids");
    if (n >= 0) {
        json_get_str_unescaped(n, c->userids, CFG_USERIDS_MAX);
    }
    /* tmdb_api_key */
    n = json_obj_gets(cfg_node, "tmdb_api_key");
    if (n >= 0 && json_get_str(n, &s, &sl) && sl > 0 && sl < CFG_TMDBKEY_MAX) {
        mem_cpy(c->tmdb_api_key, s, sl);
        c->tmdb_api_key[sl] = '\0';
    }
    /* media_types 数组 */
    n = json_obj_gets(cfg_node, "media_types");
    if (n >= 0 && json_is_array(n)) {
        c->media_types_movie = 0;
        c->media_types_tv = 0;
        int len = json_arr_len(n);
        for (int i = 0; i < len; i++) {
            int it = json_arr_get(n, i);
            if (it < 0) continue;
            if (json_get_str(it, &s, &sl)) {
                if (sl == 5 && str_ncmp(s, "movie", 5) == 0) c->media_types_movie = 1;
                else if (sl == 2 && str_ncmp(s, "tv", 2) == 0) c->media_types_tv = 1;
            }
        }
    }
    /* enabled */
    n = json_obj_gets(cfg_node, "enabled");
    int b;
    if (n >= 0 && json_get_bool(n, &b)) {
        c->enabled = b;
    }
}

int config_load(PluginConfig *c) {
    config_set_defaults(c);

    const char *raw; size_t raw_len;
    int rc = kv_get(KV_KEY_CONFIG, &raw, &raw_len);
    if (rc != 0) {
        /* 不存在: 写回默认 */
        config_save(c);
        return 1;
    }
    /* raw 是 value 的原始 JSON (可能是对象或字符串) */
    int root = json_parse(raw, raw_len);
    if (root < 0) {
        plog(LOG_WARN, "config_load: stored config unparsable, using defaults");
        config_save(c);
        return 1;
    }
    if (json_is_object(root)) {
        config_apply_json(c, root);
    } else if (json_get_str(root, &raw, &raw_len)) {
        /* 字符串形式 (旧): 尝试再解析 */
        int inner = json_parse(raw, raw_len);
        if (inner >= 0 && json_is_object(inner)) {
            config_apply_json(c, inner);
        }
    }
    return 0;
}

int config_save(const PluginConfig *c) {
    static char body[PLUGIN_MAX_RESPONSE_BYTES];
    Buf b;
    buf_init(&b, body, sizeof(body));

    buf_puts(&b, "{\"userids\":");
    buf_put_json_str(&b, c->userids);
    buf_puts(&b, ",\"tmdb_api_key\":");
    buf_put_json_str(&b, c->tmdb_api_key);
    buf_puts(&b, ",\"media_types\":[");
    int first = 1;
    if (c->media_types_movie) {
        buf_puts(&b, "\"movie\"");
        first = 0;
    }
    if (c->media_types_tv) {
        if (!first) buf_puts(&b, ",");
        buf_puts(&b, "\"tv\"");
    }
    buf_puts(&b, "],\"enabled\":");
    buf_puts(&b, c->enabled ? "true" : "false");
    buf_puts(&b, "}");

    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "config_save: overflow");
        return -1;
    }
    return kv_put(KV_KEY_CONFIG, body);
}

/* 校验; 返回 0 有效 */
int config_validate(const PluginConfig *c, char *err, size_t err_cap) {
    if (!c->enabled) {
        /* 未启用不强制校验 */
        return 0;
    }
    /* userids: 至少一个非空行 */
    int has_user = 0;
    const char *p = c->userids;
    while (*p) {
        while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
        if (*p) { has_user = 1; break; }
        while (*p && *p != '\n') p++;
    }
    if (!has_user) {
        const char *m = "请至少填写一个豆瓣用户 ID";
        size_t ml = str_len(m);
        if (ml < err_cap) mem_cpy(err, m, ml + 1);
        return -1;
    }
    if (c->tmdb_api_key[0] == '\0') {
        const char *m = "请填写 TMDB API Key";
        size_t ml = str_len(m);
        if (ml < err_cap) mem_cpy(err, m, ml + 1);
        return -1;
    }
    return 0;
}
