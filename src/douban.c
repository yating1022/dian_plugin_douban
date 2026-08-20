/*
 * douban.c — 豆瓣「想看」页 HTML 扫描器 (零 libc, 有界, 无递归)。
 *
 * 目标页面结构 (已实测):
 *   <div class="item comment-item" data-cid="...">
 *     ...
 *     <li class="title">
 *       <a href="https://movie.douban.com/subject/{id}/">
 *         <em>主标题 / 别名1 / 别名2</em> ...
 *       </a>
 *     </li>
 *     ...
 *     <span class="date">YYYY-MM-DD</span>
 *     ...
 *   </div>
 *   分页: 每页 15 条, URL 参数 ?start={offset}&sort=time;
 *   总页数在分页器 <span class="thispage" data-total-page="N">。
 *
 * 条目是扁平兄弟节点 (marker 从不嵌套), 所以每个条目的字段查找限定在
 * [本 marker, 下一 marker) 区间, 比 tag-depth 扫描更简单且对截断 HTML 安全。
 */
#include "plugin.h"
#include "douban.h"

/* 在 [hay, hay+len) 的 [start, len) 范围找 needle, 返回绝对偏移或 SIZE_MAX */
static size_t find_bounded(const char *hay, size_t len, size_t start, const char *needle) {
    size_t nl = str_len(needle);
    if (nl == 0) return start;
    for (size_t i = start; i + nl <= len; i++) {
        if (mem_cmp(hay + i, needle, nl) == 0) return i;
    }
    return SIZE_MAX;
}

/* 找 [start,end) 内第一个某字符 (c), 返回绝对偏移或 SIZE_MAX */
static size_t find_char(const char *hay, size_t len, size_t start, size_t end, char c) {
    if (start >= len || start >= end) return SIZE_MAX;
    size_t lim = end < len ? end : len;
    size_t off = str_find_char_off(hay + start, lim - start, c);
    if (off == SIZE_MAX) return SIZE_MAX;
    return start + off;
}

/* href 属性 → 完整 subject 链接 (写入 out)。返回写入长度。 */
static size_t extract_href(const char *html, size_t len, size_t start, size_t end,
                           char *out, size_t cap) {
    size_t p = find_bounded(html, len, start, "href=\"https://movie.douban.com/subject/");
    if (p == SIZE_MAX || p >= end) return 0;
    p += 6;                                  /* 跳过 href=" */
    size_t o = 0, i = p;
    while (i < end && i < len && html[i] != '"' && o < cap - 1) out[o++] = html[i++];
    out[o] = '\0';
    return o;
}

/* <em>...</em> 文本: 剥内部标签 + 反转义实体。返回写入长度。 */
static size_t extract_title(const char *html, size_t len, size_t start, size_t end,
                            char *out, size_t cap) {
    size_t em = find_bounded(html, len, start, "<em");
    if (em == SIZE_MAX || em >= end) return 0;
    size_t gt = find_char(html, len, em, end, '>');
    if (gt == SIZE_MAX) return 0;
    size_t content = gt + 1;
    size_t close = find_bounded(html, len, content, "</em>");
    if (close == SIZE_MAX || close > end) close = end;   /* 容忍缺失闭合 */

    size_t o = 0, i = content;
    while (i < close && o < cap - 1) {
        if (html[i] == '<') {
            size_t c2 = find_char(html, len, i, close, '>');
            if (c2 == SIZE_MAX) break;
            i = c2 + 1;                      /* 跳标签 (含罕见嵌套) */
            continue;
        }
        size_t seg = i;
        while (i < close && html[i] != '<') i++;
        o += xml_entity_unescape(html + seg, i - seg, out + o, cap - o);
    }
    out[o] = '\0';
    return o;
}

/* 主标题截取: "主标题 / 别名1 / 别名2" → 首个 " / " (退化 " /") 之前, 去尾空白 */
static void title_first_segment(char *t) {
    char *p = str_find(t, " / ");
    if (!p) p = str_find(t, " /");
    if (p) *p = '\0';
    str_trim(t);
}

/* <span class="date">YYYY-MM-DD</span> */
static size_t extract_date(const char *html, size_t len, size_t start, size_t end,
                           char *out, size_t cap) {
    size_t sp = find_bounded(html, len, start, "<span class=\"date\"");
    if (sp == SIZE_MAX || sp >= end) return 0;
    size_t gt = find_char(html, len, sp, end, '>');
    if (gt == SIZE_MAX) return 0;
    size_t content = gt + 1;
    size_t close = find_bounded(html, len, content, "</span>");
    if (close == SIZE_MAX || close > end) close = end;
    size_t o = close - content;
    if (o > cap - 1) o = cap - 1;
    mem_cpy(out, html + content, o);
    out[o] = '\0';
    return o;
}

int douban_total_pages(const char *html, size_t len) {
    size_t p = find_bounded(html, len, 0, "data-total-page=\"");
    if (p == SIZE_MAX) return 1;
    size_t i = p + 17;                       /* 跳过 data-total-page=" (17 字符) */
    int64_t v = 0;
    int digits = 0;
    while (i < len && html[i] >= '0' && html[i] <= '9') {
        v = v * 10 + (html[i] - '0');
        i++;
        digits++;
        if (v > 1000) return 1000;           /* 防御: 异常页数钳制 */
    }
    if (digits == 0 || v < 1) return 1;
    return (int)v;
}

int douban_scan_items(const char *html, size_t len, douban_item_cb cb, void *ctx) {
    int any = 0;
    size_t pos = 0;
    const size_t ml = str_len(DOUBAN_ITEM_MARKER);
    for (;;) {
        size_t start = find_bounded(html, len, pos, DOUBAN_ITEM_MARKER);
        if (start == SIZE_MAX) break;
        size_t next = find_bounded(html, len, start + ml, DOUBAN_ITEM_MARKER);
        if (next == SIZE_MAX) next = len;    /* 最后一个 item 以页尾为界 */

        char title[PLUGIN_MAX_TITLE_LEN];
        char link[PLUGIN_MAX_LINK_LEN];
        char pub[64];
        size_t tlen = extract_title(html, len, start, next, title, sizeof(title));
        size_t llen = extract_href(html, len, start, next, link, sizeof(link));
        size_t plen = extract_date(html, len, start, next, pub, sizeof(pub));
        title_first_segment(title);
        tlen = str_len(title);               /* 截断后重算 */

        any++;
        if (cb && tlen > 0) {
            if (!cb(ctx, title, tlen, link, llen, NULL, 0, pub, plen)) return any;
        }
        pos = next;
    }
    return any;
}
