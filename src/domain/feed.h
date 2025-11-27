#ifndef CRM_DOMAIN_FEED_H
#define CRM_DOMAIN_FEED_H

/*
 * LifeCRM - RSS/Atom Feed Parser
 *
 * Minimal feed parser supporting RSS 2.0 and Atom 1.0.
 * Uses arena allocation for parsed data.
 *
 * NASA Rule 2: Fixed bounds on items per feed (CRM_MAX_FEED_ITEMS_PER_FETCH)
 */

#include <stdint.h>
#include "core/error.h"
#include "core/arena.h"
#include "config.h"

/* Feed item (parsed from XML) */
typedef struct {
    const char *guid;           /* Unique identifier */
    const char *title;          /* Item title */
    const char *link;           /* Item URL */
    const char *author;         /* Author name (may be NULL) */
    const char *content;        /* Full content or description */
    const char *summary;        /* Summary/description */
    int64_t published_at;       /* Unix timestamp (0 if unknown) */
} FeedItem;

/* Parsed feed */
typedef struct {
    const char *title;          /* Feed title */
    const char *link;           /* Feed website URL */
    const char *description;    /* Feed description */
    FeedItem items[CRM_MAX_FEED_ITEMS_PER_FETCH];
    uint32_t item_count;
} ParsedFeed;

/*
 * Parse RSS/Atom feed from XML string.
 *
 * @param xml Feed XML content (null-terminated)
 * @param xml_len Length of XML content
 * @param arena Arena for parsed string allocations
 * @param out_feed Output parsed feed
 * @return CRM_OK on success, CRM_ERR_PARSE_FAILED on invalid XML
 *
 * @pre xml != NULL && arena != NULL && out_feed != NULL
 * @post on success, out_feed contains parsed data (strings point into arena)
 */
CrmError feed_parse(const char *xml, size_t xml_len, Arena *arena, ParsedFeed *out_feed);

/*
 * Detect feed type from XML.
 */
typedef enum {
    FEED_TYPE_UNKNOWN,
    FEED_TYPE_RSS,
    FEED_TYPE_ATOM,
} FeedType;

FeedType feed_detect_type(const char *xml, size_t xml_len);

/*
 * Fetch feed from URL.
 *
 * @param url Feed URL
 * @param arena Arena for response buffer
 * @param out_xml Output XML content
 * @param out_len Output content length
 * @return CRM_OK on success
 *
 * Note: Uses blocking I/O. Call from background thread if needed.
 */
CrmError feed_fetch(const char *url, Arena *arena, const char **out_xml, size_t *out_len);

#endif /* CRM_DOMAIN_FEED_H */
