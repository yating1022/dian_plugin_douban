#ifndef DIAN115_KV_H
#define DIAN115_KV_H

#include "plugin.h"

/* KV GET: 读取 key 的 value (JSON 对象值或任意 JSON)。
 *   返回 0: 读取成功且存在; 1: 404 不存在; -1: 其他错误。
 *   value_out/value_len 指向响应里 value 的原始 JSON 文本 (仅当存在时)。 */
int kv_get(const char *key, const char **value_out, size_t *value_len);

/* KV PUT: 写入 key = value (value 为 JSON 文本)。
 *   返回 0 成功; -1 失败。 */
int kv_put(const char *key, const char *value_json);

/* 便捷: 读 history (JSON 数组文本)。 */
int kv_get_history(const char **value_out, size_t *value_len);

/* 便捷: 写 history。 */
int kv_put_history(const char *array_json);

#endif /* DIAN115_KV_H */
