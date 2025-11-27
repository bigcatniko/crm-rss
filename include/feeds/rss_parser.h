#ifndef CRM_RSS_PARSER_H
#define CRM_RSS_PARSER_H

#include "core/arena.h"
#include "core/error.h"
#include <stddef.h>
#include <stdbool.h>

#define RSS_MAX_ITEMS 100
#define RSS_MAX_TITLE_LEN 512
#define RSS_MAX_LINK_LEN 2048
#define RSS_MAX_DESCRIPTION_LEN 65536
#define RSS_MAX_GUID_LEN 512

typedef struct {
    const char *title;
    const char *link;
    const char *description;
    const char *guid;
    const char *pub_date;
    bool is_read;
} RssFeedItem;

typedef struct {
    const char *title;
    const char *link;
    const char *description;
    RssFeedItem *items;
    size_t item_count;
} RssFeed;

// Parse RSS 2.0 or Atom 1.0 feed from XML content
// Returns CRM_OK on success, populates feed struct
CrmError rss_parse(Arena *arena, const char *xml_content, size_t content_len, RssFeed *out_feed);

// Detect feed type from content
typedef enum { FEED_TYPE_UNKNOWN, FEED_TYPE_RSS, FEED_TYPE_ATOM } FeedType;
FeedType rss_detect_type(const char *xml_content, size_t content_len);

#endif
