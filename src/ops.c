/*
 * ops.c — op 分发器 (health / state / action / job / event)。
 *
 * 入参 envelope: {"op": "...", "invocation_id": "...", "payload": {...}}
 * 响应 (成功): {"status":"succeeded","state_version":"...","state":{...}|"result":{...}}
 * 响应 (失败): {"status":"failed","message":"..."}
 */
#include "plugin.h"
#include "json.h"
#include "config.h"
#include "sync.h"
#include "kv.h"
#include "buf.h"

/* 供 dian115_invoke 使用的响应 Buf 指针 (abi.c) */
void ops_dispatch(const char *envelope, size_t env_len, Buf *resp);

/* 从 payload 解析 config 并应用 (save_config)
 * payload: {"id":"save_config","input":{...配置字段...},"context":{...}} */
static void handle_save_config(const char *payload, size_t payload_len, Buf *resp) {
    int root = json_parse(payload, payload_len);
    if (root < 0) {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":\"payload 解析失败\"}");
        return;
    }
    int cfg_node = json_obj_gets(root, "input");
    if (cfg_node < 0 || !json_is_object(cfg_node)) {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":\"缺少 input\"}");
        return;
    }

    PluginConfig c;
    config_set_defaults(&c);

    /* 从 cfg_node 读取字段 (复用 config_apply_json 逻辑, 但它是 static, 这里内联) */
    const char *s; size_t sl;
    int n = json_obj_gets(cfg_node, "userids");
    if (n >= 0) {
        json_get_str_unescaped(n, c.userids, CFG_USERIDS_MAX);
    }
    n = json_obj_gets(cfg_node, "tmdb_api_key");
    if (n >= 0 && json_get_str(n, &s, &sl) && sl > 0 && sl < CFG_TMDBKEY_MAX) {
        mem_cpy(c.tmdb_api_key, s, sl);
        c.tmdb_api_key[sl] = '\0';
    }
    n = json_obj_gets(cfg_node, "media_types");
    if (n >= 0 && json_is_array(n)) {
        c.media_types_movie = 0;
        c.media_types_tv = 0;
        int len = json_arr_len(n);
        for (int i = 0; i < len; i++) {
            int it = json_arr_get(n, i);
            if (it < 0) continue;
            if (json_get_str(it, &s, &sl)) {
                if (sl == 5 && str_ncmp(s, "movie", 5) == 0) c.media_types_movie = 1;
                else if (sl == 2 && str_ncmp(s, "tv", 2) == 0) c.media_types_tv = 1;
            }
        }
    }
    n = json_obj_gets(cfg_node, "enabled");
    int b;
    if (n >= 0 && json_get_bool(n, &b)) c.enabled = b;

    /* 校验 */
    char err[128];
    if (config_validate(&c, err, sizeof(err)) != 0) {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":");
        buf_put_json_str(resp, err);
        buf_puts(resp, "}");
        return;
    }

    if (config_save(&c) != 0) {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":\"保存失败\"}");
        return;
    }
    sync_reload_config();
    buf_puts(resp, "{\"status\":\"succeeded\",\"state_version\":\"v1\",\"result\":{\"ok\":true}}");
}

/* 构造 state 响应:
 * {"status":"succeeded","state_version":"...","state":{"config":{...},"history":[...]}}
 * UI source 路径 (state.config / state.history) 与 state 对象对齐。 */
static void build_state(Buf *resp) {
    const PluginConfig *c = sync_get_config();
    buf_puts(resp, "{\"status\":\"succeeded\",\"state_version\":\"v1\",\"state\":{");
    buf_puts(resp, "\"config\":{");
    buf_puts(resp, "\"userids\":");
    buf_put_json_str(resp, c->userids);
    buf_puts(resp, ",\"tmdb_api_key\":");
    buf_put_json_str(resp, c->tmdb_api_key);
    buf_puts(resp, ",\"media_types\":[");
    int first = 1;
    if (c->media_types_movie) { buf_puts(resp, "\"movie\""); first = 0; }
    if (c->media_types_tv) { if (!first) buf_puts(resp, ","); buf_puts(resp, "\"tv\""); }
    buf_puts(resp, "],\"enabled\":");
    buf_puts(resp, c->enabled ? "true" : "false");
    buf_puts(resp, "},\"history\":");
    /* 读 KV history */
    const char *raw; size_t raw_len;
    if (kv_get_history(&raw, &raw_len) == 0) {
        buf_append(resp, raw, raw_len);
    } else {
        buf_puts(resp, "[]");
    }
    buf_puts(resp, "}}");
}

/* 构造 sync summary 响应 (action/job 通用 result) */
static void build_sync_result(Buf *resp, SyncSummary *s) {
    buf_puts(resp, "{\"status\":\"succeeded\",\"state_version\":\"v1\",\"result\":{\"ok\":true,\"summary\":{");
    buf_puts(resp, "\"users_checked\":");
    buf_put_i64(resp, s->users_checked);
    buf_puts(resp, ",\"items_seen\":");
    buf_put_i64(resp, s->items_seen);
    buf_puts(resp, ",\"items_subscribed\":");
    buf_put_i64(resp, s->items_subscribed);
    buf_puts(resp, ",\"items_skipped\":");
    buf_put_i64(resp, s->items_skipped);
    buf_puts(resp, ",\"items_failed\":");
    buf_put_i64(resp, s->items_failed);
    buf_puts(resp, "}}}");
}

void ops_dispatch(const char *envelope, size_t env_len, Buf *resp) {
    int root = json_parse(envelope, env_len);
    if (root < 0) {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":\"envelope 解析失败\"}");
        return;
    }

    int op_node = json_obj_gets(root, "op");
    const char *op; size_t op_len;
    if (op_node < 0 || !json_get_str(op_node, &op, &op_len)) {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":\"缺少 op\"}");
        return;
    }

    /* payload 节点 */
    int payload_node = json_obj_gets(root, "payload");
    const char *payload = "";
    size_t payload_len = 0;
    if (payload_node >= 0) {
        if (json_is_object(payload_node) || json_is_array(payload_node)) {
            json_node_raw(payload_node, &payload, &payload_len);
        }
    }

    if (op_len == 6 && str_ncmp(op, "health", 6) == 0) {
        buf_puts(resp, "{\"status\":\"succeeded\",\"state_version\":\"v1\",\"result\":{\"healthy\":true}}");
    } else if (op_len == 5 && str_ncmp(op, "state", 5) == 0) {
        build_state(resp);
    } else if (op_len == 6 && str_ncmp(op, "action", 6) == 0) {
        /* payload: {"id":"save_config"|"run_sync","input":{...},"context":{...}} */
        int root_p = json_parse(payload, payload_len);
        const char *act = NULL; size_t act_len = 0;
        if (root_p >= 0) {
            int an = json_obj_gets(root_p, "id");
            if (an >= 0) json_get_str(an, &act, &act_len);
        }
        if (act && act_len == 11 && str_ncmp(act, "save_config", 11) == 0) {
            handle_save_config(payload, payload_len, resp);
        } else if (act && act_len == 8 && str_ncmp(act, "run_sync", 8) == 0) {
            SyncSummary s;
            sync_run(&s);
            build_sync_result(resp, &s);
        } else {
            buf_puts(resp, "{\"status\":\"failed\",\"message\":\"未知 action\"}");
        }
    } else if (op_len == 3 && str_ncmp(op, "job", 3) == 0) {
        /* payload: {"handler":"sync"} */
        int root_p = json_parse(payload, payload_len);
        const char *handler = NULL; size_t hl = 0;
        if (root_p >= 0) {
            int hn = json_obj_gets(root_p, "handler");
            if (hn >= 0) json_get_str(hn, &handler, &hl);
        }
        if (handler && hl == 4 && str_ncmp(handler, "sync", 4) == 0) {
            SyncSummary s;
            sync_run(&s);
            build_sync_result(resp, &s);
        } else {
            buf_puts(resp, "{\"status\":\"failed\",\"message\":\"未知 job handler\"}");
        }
    } else if (op_len == 5 && str_ncmp(op, "event", 5) == 0) {
        buf_puts(resp, "{\"status\":\"succeeded\",\"state_version\":\"v1\",\"result\":{\"ok\":true}}");
    } else {
        buf_puts(resp, "{\"status\":\"failed\",\"message\":\"未知 op\"}");
    }
}
