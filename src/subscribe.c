/*
 * subscribe.c — 订阅 profile 获取 + 订阅创建。
 *
 * 流程:
 *   1) GET /plugin-api/v1/subscription-profiles
 *      → {"data":{"items":[{"profile_ref":"sprof_...","alias":"...","engine":"pt|aggregate","name":"...","media_types":[...]}]},"meta":{...}}
 *   2) POST /plugin-api/v1/subscriptions  (需要 Idempotency-Key)
 *      aggregate: {"engine":"aggregate","media":{"tmdb_id":N,"media_type":"movie|tv","season":0},
 *                  "options":{"profile_ref":"...","enabled_sources":["dianying","pt","tg"]},
 *                  "metadata":{"label":"豆瓣想看"}}
 *      pt:       {"engine":"pt","media":{...},"options":{"profile_ref":"..."},"metadata":{"label":"豆瓣想看"}}
 */
#include "plugin.h"
#include "buf.h"
#include "subscribe.h"
#include "json.h"

int host_request(const char *method, const char *path,
                 const char *headers_json, const char *body_json,
                 char *resp, size_t resp_cap, size_t *resp_len);

static char sub_resp[PLUGIN_MAX_RESPONSE_BYTES];

int subscribe_get_profile(const char *media_type, char *out_ref, size_t cap, int *out_engine_pt) {
    size_t resp_len = 0;
    int rc = host_request("GET", "/plugin-api/v1/subscription-profiles", NULL, NULL,
                          sub_resp, sizeof(sub_resp), &resp_len);
    if (rc != 0) {
        plog(LOG_ERROR, "subscribe_get_profile: host fail");
        return -1;
    }
    int root = json_parse(sub_resp, resp_len);
    if (root < 0) return -1;
    int data = json_obj_gets(root, "data");
    if (data < 0 || !json_is_object(data)) return -1;
    int items = json_obj_gets(data, "items");
    if (items < 0 || !json_is_array(items)) return -1;

    int len = json_arr_len(items);
    for (int i = 0; i < len; i++) {
        int item = json_arr_get(items, i);
        if (item < 0 || !json_is_object(item)) continue;
        int pref = json_obj_gets(item, "profile_ref");
        const char *p; size_t pl;
        if (pref < 0 || !json_get_str(pref, &p, &pl)) continue;
        if (pl == 0 || pl >= cap) continue;

        int engine_pt = 0;
        int enode = json_obj_gets(item, "engine");
        const char *e; size_t el;
        if (enode >= 0 && json_get_str(enode, &e, &el) && el == 2 && str_ncmp(e, "pt", 2) == 0) {
            engine_pt = 1;
        }

        /* media_types 匹配: 若 profile 声明了 media_types, 检查是否含我们的类型 */
        int mtypes = json_obj_gets(item, "media_types");
        if (mtypes >= 0 && json_is_array(mtypes) && json_arr_len(mtypes) > 0) {
            int matched = 0;
            int ml = json_arr_len(mtypes);
            for (int k = 0; k < ml; k++) {
                int mt = json_arr_get(mtypes, k);
                const char *ms; size_t msl;
                if (mt >= 0 && json_get_str(mt, &ms, &msl)) {
                    size_t want_len = str_len(media_type);
                    if (msl == want_len && str_ncmp(ms, media_type, want_len) == 0) {
                        matched = 1;
                        break;
                    }
                }
            }
            if (!matched) continue;
        }

        mem_cpy(out_ref, p, pl);
        out_ref[pl] = '\0';
        *out_engine_pt = engine_pt;
        return 0;
    }

    /* 没有匹配 media_type 的 profile, 退而取第一个任意 */
    for (int i = 0; i < len; i++) {
        int item = json_arr_get(items, i);
        if (item < 0 || !json_is_object(item)) continue;
        int pref = json_obj_gets(item, "profile_ref");
        const char *p; size_t pl;
        if (pref < 0 || !json_get_str(pref, &p, &pl)) continue;
        if (pl == 0 || pl >= cap) continue;
        int engine_pt = 0;
        int enode = json_obj_gets(item, "engine");
        const char *e; size_t el;
        if (enode >= 0 && json_get_str(enode, &e, &el) && el == 2 && str_ncmp(e, "pt", 2) == 0) {
            engine_pt = 1;
        }
        mem_cpy(out_ref, p, pl);
        out_ref[pl] = '\0';
        *out_engine_pt = engine_pt;
        return 0;
    }
    plog(LOG_WARN, "subscribe_get_profile: no profile available");
    return -1;
}

int subscribe_create(const char *profile_ref, int engine_pt,
                     int32_t tmdb_id, const char *media_type,
                     const char *doubanid, SubscribeResult *out) {
    /* 构造请求 body */
    static char body[4096];
    Buf b;
    buf_init(&b, body, sizeof(body));

    buf_puts(&b, "{\"engine\":");
    buf_puts(&b, engine_pt ? "\"pt\"" : "\"aggregate\"");
    buf_puts(&b, ",\"media\":{\"tmdb_id\":");
    buf_put_i64(&b, tmdb_id);
    buf_puts(&b, ",\"media_type\":\"");
    buf_puts(&b, media_type);
    buf_puts(&b, "\",\"season\":0},\"options\":{\"profile_ref\":\"");
    buf_puts(&b, profile_ref);
    buf_puts(&b, "\"");
    if (!engine_pt) {
        buf_puts(&b, ",\"enabled_sources\":[\"dianying\",\"pt\",\"tg\"]");
    }
    buf_puts(&b, "},\"metadata\":{\"label\":\"豆瓣想看\"}}");
    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "subscribe_create: body overflow");
        return -1;
    }

    /* Idempotency-Key: dwsub-douban-{doubanid} (13 + id ≥ 16, ≤128) */
    static char headers[256];
    buf_init(&b, headers, sizeof(headers));
    buf_puts(&b, "{\"Idempotency-Key\":\"");
    buf_puts(&b, PLUGIN_IDEMPOTENCY_PREFIX);
    buf_puts(&b, doubanid);
    buf_puts(&b, "\"}");
    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "subscribe_create: headers overflow");
        return -1;
    }

    size_t resp_len = 0;
    int rc = host_request("POST", "/plugin-api/v1/subscriptions", headers, body,
                          sub_resp, sizeof(sub_resp), &resp_len);
    if (rc != 0) {
        plog(LOG_ERROR, "subscribe_create: host fail");
        out->created = 0;
        out->status = -1;
        return -1;
    }

    int root = json_parse(sub_resp, resp_len);
    out->job_ref[0] = '\0';
    out->created = 0;
    out->status = 0;
    if (root < 0) return -1;

    /* 尝试读 job_ref (JobAcceptedResponse: data.job_ref) */
    int data = json_obj_gets(root, "data");
    if (data >= 0 && json_is_object(data)) {
        int jr = json_obj_gets(data, "job_ref");
        const char *j; size_t jl;
        if (jr >= 0 && json_get_str(jr, &j, &jl) && jl > 0 && jl < sizeof(out->job_ref)) {
            mem_cpy(out->job_ref, j, jl);
            out->job_ref[jl] = '\0';
        }
    }
    /* 尝试读 problem code */
    int code_node = json_obj_gets(root, "code");
    if (code_node >= 0) {
        const char *c; size_t cl;
        if (json_get_str(code_node, &c, &cl)) {
            char tmp[64];
            size_t n = cl < sizeof(tmp) - 1 ? cl : sizeof(tmp) - 1;
            mem_cpy(tmp, c, n);
            tmp[n] = '\0';
            plog(LOG_WARN, "subscribe_create: problem code=%s", tmp);
        }
    }

    /* 202 视为成功 (JobAccepted) */
    out->created = (out->job_ref[0] != '\0');
    return out->created ? 0 : -1;
}
