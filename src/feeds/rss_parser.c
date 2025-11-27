#define _DEFAULT_SOURCE
#include "feeds/rss_parser.h"
#include "core/arena.h"
#include "core/error.h"
#include <string.h>
#include <ctype.h>
#include <stdbool.h>
#include <assert.h>

static CrmError extract_element_content(Arena *restrict arena,
                                         const char *restrict xml,
                                         size_t xml_len,
                                         const char *restrict tag,
                                         const char **restrict out_result);

static const char *skip_whitespace(const char *restrict str, const char *restrict end) {
    assert(str != NULL);
    assert(end != NULL);
    assert(str <= end);

    while (str < end && isspace((unsigned char)*str)) {
        str++;
    }
    return str;
}

static const char *find_tag_start(const char *restrict xml,
                                   const char *restrict end,
                                   const char *restrict tag) {
    assert(xml != NULL);
    assert(end != NULL);
    assert(tag != NULL);
    assert(xml <= end);

    size_t tag_len = strlen(tag);
    const char *pos = xml;

    for (size_t i = 0; i < (size_t)(end - xml) && pos < end; i++) {
        if (*pos == '<' && (pos + tag_len + 1) < end) {
            pos++;
            if (strncmp(pos, tag, tag_len) == 0) {
                char next = pos[tag_len];
                if (next == '>' || next == ' ' || next == '\t') {
                    while (pos < end && *pos != '>') {
                        pos++;
                    }
                    if (pos < end) {
                        return pos + 1;
                    }
                }
            }
        }
        pos++;
    }
    return NULL;
}

static const char *find_tag_end(const char *restrict xml,
                                const char *restrict end,
                                const char *restrict tag) {
    assert(xml != NULL);
    assert(end != NULL);
    assert(tag != NULL);
    assert(xml <= end);

    size_t tag_len = strlen(tag);
    const char *pos = xml;

    for (size_t i = 0; i < (size_t)(end - xml) && pos < end; i++) {
        if (*pos == '<' && pos + 1 < end && pos[1] == '/') {
            pos += 2;
            if ((pos + tag_len) <= end && strncmp(pos, tag, tag_len) == 0) {
                if (pos[tag_len] == '>') {
                    return pos - 2;
                }
            }
        }
        pos++;
    }
    return NULL;
}

static CrmError find_tag_content(const char *restrict xml,
                                  size_t len,
                                  const char *restrict tag,
                                  const char **restrict out_start,
                                  size_t *restrict out_len) {
    assert(xml != NULL);
    assert(tag != NULL);
    assert(out_start != NULL);
    assert(out_len != NULL);

    if (len == 0) {
        return CRM_ERR_INVALID_ARG;
    }

    const char *end = xml + len;
    const char *start = find_tag_start(xml, end, tag);

    if (start == NULL) {
        *out_start = NULL;
        *out_len = 0;
        return CRM_OK;
    }

    const char *tag_end = find_tag_end(start, end, tag);
    if (tag_end == NULL) {
        *out_start = NULL;
        *out_len = 0;
        return CRM_OK;
    }

    start = skip_whitespace(start, tag_end);

    if (start + 9 <= tag_end && strncmp(start, "<![CDATA[", 9) == 0) {
        start += 9;
        const char *cdata_end = start;
        for (size_t i = 0; i < (size_t)(tag_end - start) && cdata_end + 2 < tag_end; i++) {
            if (strncmp(cdata_end, "]]>", 3) == 0) {
                *out_start = start;
                *out_len = cdata_end - start;
                return CRM_OK;
            }
            cdata_end++;
        }
    }

    *out_start = start;
    *out_len = tag_end - start;
    return CRM_OK;
}

static CrmError decode_xml_entities(Arena *restrict arena,
                                     const char *restrict input,
                                     size_t len,
                                     const char **restrict out_decoded) {
    assert(arena != NULL);
    assert(input != NULL);
    assert(out_decoded != NULL);

    if (len == 0) {
        *out_decoded = "";
        return CRM_OK;
    }

    char *buffer = arena_alloc(arena, len + 1, 1);
    if (buffer == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    size_t out_pos = 0;
    for (size_t i = 0; i < len && out_pos < len; i++) {
        if (input[i] == '&' && i + 3 < len) {
            if (strncmp(&input[i], "&lt;", 4) == 0) {
                buffer[out_pos++] = '<';
                i += 3;
            } else if (strncmp(&input[i], "&gt;", 4) == 0) {
                buffer[out_pos++] = '>';
                i += 3;
            } else if (i + 4 < len && strncmp(&input[i], "&amp;", 5) == 0) {
                buffer[out_pos++] = '&';
                i += 4;
            } else if (i + 5 < len && strncmp(&input[i], "&quot;", 6) == 0) {
                buffer[out_pos++] = '"';
                i += 5;
            } else if (i + 5 < len && strncmp(&input[i], "&apos;", 6) == 0) {
                buffer[out_pos++] = '\'';
                i += 5;
            } else {
                buffer[out_pos++] = input[i];
            }
        } else {
            buffer[out_pos++] = input[i];
        }
    }

    buffer[out_pos] = '\0';
    *out_decoded = buffer;
    return CRM_OK;
}

static const char *extract_href(Arena *restrict arena,
                                const char *restrict link_tag,
                                size_t len) {
    assert(arena != NULL);
    assert(link_tag != NULL);

    const char *href_start = NULL;
    const char *end = link_tag + len;

    for (size_t i = 0; i < len && link_tag + i + 5 < end; i++) {
        if (strncmp(&link_tag[i], "href=", 5) == 0) {
            href_start = &link_tag[i + 5];
            break;
        }
    }

    if (href_start == NULL) {
        return "";
    }

    char quote = '\0';
    if (*href_start == '"' || *href_start == '\'') {
        quote = *href_start;
        href_start++;
    }

    const char *href_end = href_start;
    for (size_t i = 0; i < (size_t)(end - href_start); i++) {
        if (quote != '\0' && *href_end == quote) {
            break;
        }
        if (quote == '\0' && (*href_end == ' ' || *href_end == '>')) {
            break;
        }
        href_end++;
    }

    size_t href_len = href_end - href_start;
    char *result = arena_alloc(arena, href_len + 1, 1);
    if (result == NULL) {
        return "";
    }

    memcpy(result, href_start, href_len);
    result[href_len] = '\0';
    return result;
}

static CrmError parse_rss_item(Arena *restrict arena,
                                const char *restrict item_xml,
                                size_t len,
                                RssFeedItem *restrict out_item) {
    assert(arena != NULL);
    assert(item_xml != NULL);
    assert(out_item != NULL);

    memset(out_item, 0, sizeof(RssFeedItem));
    out_item->is_read = false;

    CrmError err;

    err = extract_element_content(arena, item_xml, len, "title", &out_item->title);
    if (err != CRM_OK) {
        return err;
    }

    err = extract_element_content(arena, item_xml, len, "link", &out_item->link);
    if (err != CRM_OK) {
        return err;
    }

    err = extract_element_content(arena, item_xml, len, "description", &out_item->description);
    if (err != CRM_OK) {
        return err;
    }

    err = extract_element_content(arena, item_xml, len, "guid", &out_item->guid);
    if (err != CRM_OK) {
        return err;
    }

    err = extract_element_content(arena, item_xml, len, "pubDate", &out_item->pub_date);
    if (err != CRM_OK) {
        return err;
    }

    return CRM_OK;
}

static CrmError extract_element_content(Arena *restrict arena,
                                         const char *restrict xml,
                                         size_t xml_len,
                                         const char *restrict tag,
                                         const char **restrict out_result) {
    assert(arena != NULL);
    assert(xml != NULL);
    assert(tag != NULL);
    assert(out_result != NULL);

    const char *content = NULL;
    size_t content_len = 0;

    CrmError err = find_tag_content(xml, xml_len, tag, &content, &content_len);
    if (err != CRM_OK) {
        return err;
    }

    if (content == NULL || content_len == 0) {
        *out_result = "";
        return CRM_OK;
    }

    return decode_xml_entities(arena, content, content_len, out_result);
}

static CrmError parse_atom_entry(Arena *restrict arena,
                                  const char *restrict entry_xml,
                                  size_t len,
                                  RssFeedItem *restrict out_item) {
    assert(arena != NULL);
    assert(entry_xml != NULL);
    assert(out_item != NULL);

    memset(out_item, 0, sizeof(RssFeedItem));
    out_item->is_read = false;

    CrmError err;

    err = extract_element_content(arena, entry_xml, len, "title", &out_item->title);
    if (err != CRM_OK) {
        return err;
    }

    const char *link_content = NULL;
    size_t link_len = 0;
    err = find_tag_content(entry_xml, len, "link", &link_content, &link_len);
    if (err == CRM_OK && link_content != NULL && link_len > 0) {
        out_item->link = extract_href(arena, link_content, link_len);
    } else {
        out_item->link = "";
    }

    err = extract_element_content(arena, entry_xml, len, "summary", &out_item->description);
    if (err != CRM_OK) return err;
    if (out_item->description[0] == '\0') {
        err = extract_element_content(arena, entry_xml, len, "content", &out_item->description);
        if (err != CRM_OK) return err;
    }

    err = extract_element_content(arena, entry_xml, len, "id", &out_item->guid);
    if (err != CRM_OK) return err;

    err = extract_element_content(arena, entry_xml, len, "published", &out_item->pub_date);
    if (err != CRM_OK) return err;
    if (out_item->pub_date[0] == '\0') {
        err = extract_element_content(arena, entry_xml, len, "updated", &out_item->pub_date);
        if (err != CRM_OK) return err;
    }

    return CRM_OK;
}

static CrmError parse_rss_channel(Arena *restrict arena,
                                   const char *restrict channel_xml,
                                   size_t channel_len,
                                   RssFeed *restrict out_feed) {
    assert(arena != NULL);
    assert(channel_xml != NULL);
    assert(out_feed != NULL);

    CrmError err;

    err = extract_element_content(arena, channel_xml, channel_len, "title", &out_feed->title);
    if (err != CRM_OK) return err;

    err = extract_element_content(arena, channel_xml, channel_len, "link", &out_feed->link);
    if (err != CRM_OK) return err;

    err = extract_element_content(arena, channel_xml, channel_len, "description", &out_feed->description);
    if (err != CRM_OK) return err;

    RssFeedItem *items = arena_alloc(arena, sizeof(RssFeedItem) * RSS_MAX_ITEMS,
                                      _Alignof(RssFeedItem));
    if (items == NULL) return CRM_ERR_ALLOC_FAILED;

    size_t item_count = 0;
    const char *item_search = channel_xml;
    const char *channel_end = channel_xml + channel_len;

    for (size_t i = 0; i < RSS_MAX_ITEMS && item_search < channel_end; i++) {
        const char *item_start = find_tag_start(item_search, channel_end, "item");
        if (item_start == NULL) break;

        const char *item_end = find_tag_end(item_start, channel_end, "item");
        if (item_end == NULL) break;

        size_t item_len = item_end - item_start;
        err = parse_rss_item(arena, item_start, item_len, &items[item_count]);
        if (err == CRM_OK) item_count++;

        item_search = item_end + 7;
    }

    out_feed->items = items;
    out_feed->item_count = item_count;
    return CRM_OK;
}

static CrmError parse_atom_feed(Arena *restrict arena,
                                 const char *restrict feed_xml,
                                 size_t feed_len,
                                 RssFeed *restrict out_feed) {
    assert(arena != NULL);
    assert(feed_xml != NULL);
    assert(out_feed != NULL);

    CrmError err;

    err = extract_element_content(arena, feed_xml, feed_len, "title", &out_feed->title);
    if (err != CRM_OK) return err;

    const char *link_content = NULL;
    size_t link_len = 0;
    err = find_tag_content(feed_xml, feed_len, "link", &link_content, &link_len);
    if (err == CRM_OK && link_content != NULL && link_len > 0) {
        out_feed->link = extract_href(arena, link_content, link_len);
    } else {
        out_feed->link = "";
    }

    err = extract_element_content(arena, feed_xml, feed_len, "subtitle", &out_feed->description);
    if (err != CRM_OK) return err;

    RssFeedItem *items = arena_alloc(arena, sizeof(RssFeedItem) * RSS_MAX_ITEMS,
                                      _Alignof(RssFeedItem));
    if (items == NULL) return CRM_ERR_ALLOC_FAILED;

    size_t item_count = 0;
    const char *entry_search = feed_xml;
    const char *feed_end = feed_xml + feed_len;

    for (size_t i = 0; i < RSS_MAX_ITEMS && entry_search < feed_end; i++) {
        const char *entry_start = find_tag_start(entry_search, feed_end, "entry");
        if (entry_start == NULL) break;

        const char *entry_end = find_tag_end(entry_start, feed_end, "entry");
        if (entry_end == NULL) break;

        size_t entry_len = entry_end - entry_start;
        err = parse_atom_entry(arena, entry_start, entry_len, &items[item_count]);
        if (err == CRM_OK) item_count++;

        entry_search = entry_end + 8;
    }

    out_feed->items = items;
    out_feed->item_count = item_count;
    return CRM_OK;
}

FeedType rss_detect_type(const char *xml_content, size_t content_len) {
    if (xml_content == NULL || content_len == 0) {
        return FEED_TYPE_UNKNOWN;
    }

    const char *end = xml_content + content_len;
    const char *pos = xml_content;

    for (size_t i = 0; i < content_len && pos < end; i++) {
        if (pos + 4 < end && strncmp(pos, "<rss", 4) == 0) {
            return FEED_TYPE_RSS;
        }
        if (pos + 5 < end && strncmp(pos, "<feed", 5) == 0) {
            return FEED_TYPE_ATOM;
        }
        pos++;
    }

    return FEED_TYPE_UNKNOWN;
}

CrmError rss_parse(Arena *restrict arena,
                   const char *restrict xml_content,
                   size_t content_len,
                   RssFeed *restrict out_feed) {
    assert(arena != NULL);
    assert(xml_content != NULL);
    assert(out_feed != NULL);

    if (arena == NULL || xml_content == NULL || out_feed == NULL) {
        return CRM_ERR_INVALID_ARG;
    }

    if (content_len == 0) {
        return CRM_ERR_INVALID_ARG;
    }

    memset(out_feed, 0, sizeof(RssFeed));

    FeedType feed_type = rss_detect_type(xml_content, content_len);
    if (feed_type == FEED_TYPE_UNKNOWN) {
        return CRM_ERR_PARSE_FAILED;
    }

    CrmError err;

    if (feed_type == FEED_TYPE_RSS) {
        const char *channel = NULL;
        size_t channel_len = 0;
        err = find_tag_content(xml_content, content_len, "channel", &channel, &channel_len);
        if (err != CRM_OK || channel == NULL) {
            return CRM_ERR_PARSE_FAILED;
        }

        return parse_rss_channel(arena, channel, channel_len, out_feed);

    } else if (feed_type == FEED_TYPE_ATOM) {
        return parse_atom_feed(arena, xml_content, content_len, out_feed);
    }

    return CRM_ERR_PARSE_FAILED;
}
