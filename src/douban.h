#ifndef DIAN115_DOUBAN_H
#define DIAN115_DOUBAN_H

#include "plugin.h"

/* 豆瓣想看页固定事实 (本会话实测) */
#define DOUBAN_ITEM_MARKER    "<div class=\"item comment-item\""
#define DOUBAN_ITEM_PER_PAGE  15          /* 每页条目数 */
#define DOUBAN_MAX_PAGES      20          /* 单用户分页上限 (20*15=300 条, 防御) */

/* 条目回调 (与旧 xml_item_cb 同签名, 让 sync.c 的 on_item 原样复用);
 * 返回 0 停止扫描。 */
typedef int (*douban_item_cb)(void *ctx,
                              const char *title, size_t title_len,
                              const char *link, size_t link_len,
                              const char *desc, size_t desc_len,
                              const char *pubdate, size_t pubdate_len);

/* 从页 HTML 提取总页数 (分页器 data-total-page="N"); 未找到返回 1 */
int douban_total_pages(const char *html, size_t html_len);

/* 扫描所有 <div class="item comment-item">, 提取主标题(第一个 / 段)/link/日期,
 * 逐条回调。返回扫描到的条数; 回调请求停止返回当前条数。 */
int douban_scan_items(const char *html, size_t html_len, douban_item_cb cb, void *ctx);

#endif /* DIAN115_DOUBAN_H */
