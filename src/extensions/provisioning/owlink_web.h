/**
 * @file owlink_web.h
 * @brief The setup page's HTTP and DNS: a request parsed as a stream, the forms decoded, every
 *        response written from fixed inputs at any offset, and DNS answers that point every name
 *        at the access point; also the page's types (fields, texts, the settings).
 *
 * Pure: no I/O. owlink_prov.c moves the bytes. docs/provisioning.md#the-web-server-dns-and-dhcp
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_WEB_H
#define OWLINK_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The most fields the setup page can have: a build-wide define, 0 to 6 (0: none, and none of
 *  their memory). docs/provisioning.md#the-switches */
#ifndef OWLINK_PROV_FIELDS_MAX
#if defined(ARDUINO_UNOWIFIR4)
#define OWLINK_PROV_FIELDS_MAX 0U
#else
#define OWLINK_PROV_FIELDS_MAX 6U
#endif
#endif
#if OWLINK_PROV_FIELDS_MAX > 6
#error "OWLINK_PROV_FIELDS_MAX must be 0 to 6"
#endif

/** The longest path and Host kept; a longer one is cut and marked. */
#define OWLINK_WEB_PATH_MAX 64U
#define OWLINK_WEB_HOST_MAX 64U
/** The longest request or header line (longer: 400), and the longest body kept (longer: read to
 *  its end and marked); a build-wide define. */
#define OWLINK_WEB_LINE_MAX 256U
#ifndef OWLINK_WEB_BODY_MAX
#define OWLINK_WEB_BODY_MAX (512U + (192U * OWLINK_PROV_FIELDS_MAX))
#endif

/** Methods. */
#define OWLINK_WEB_GET 1U
#define OWLINK_WEB_POST 2U
#define OWLINK_WEB_OTHER 3U

/** owlink_web_feed(): not complete yet, complete, or malformed (answered 400). */
#define OWLINK_WEB_REQ_MORE 0U
#define OWLINK_WEB_REQ_DONE 1U
#define OWLINK_WEB_REQ_BAD 2U

/** A request as it arrives: only what the routes need. */
typedef struct
{
  uint8_t phase;
  uint8_t method;
  char method_text[8];
  uint8_t method_len;
  char path[OWLINK_WEB_PATH_MAX + 1U];
  uint8_t path_len;
  bool path_long;
  char host[OWLINK_WEB_HOST_MAX + 1U];
  uint8_t host_len;
  bool has_host;
  bool host_long;
  uint32_t content_length;
  uint16_t line_len;
  uint8_t name_len;
  uint8_t name_match; /* the header names still possible */
  uint8_t which;      /* the value being read */
  bool value_started;
  bool body_long;     /* the body was over OWLINK_WEB_BODY_MAX: read to its end, not kept */
  uint32_t body_seen; /* the body bytes read, kept or not */
  uint16_t body_len;
  uint8_t body[OWLINK_WEB_BODY_MAX];
} owlink_web_request_t;

/** A fresh request. */
void owlink_web_request_reset(owlink_web_request_t *r);

/** Bytes in; *used: how many it took (it stops at the request's end). */
uint8_t owlink_web_feed(owlink_web_request_t *r, const uint8_t *data, size_t len, size_t *used);

/** owlink_web_form() and owlink_web_field(): the outcome. */
#define OWLINK_WEB_FORM_OK 0U
#define OWLINK_WEB_FORM_BAD 1U     /* a bad escape or a %00 */
#define OWLINK_WEB_FORM_LONG 2U    /* a field over its limit */
#define OWLINK_WEB_FORM_NO_SSID 3U /* no ssid, or an empty one */

/** The form's ssid (a listed network; none chosen: the typed "other") and password (absent:
 *  "") decoded into terminated text. */
uint8_t owlink_web_form(const uint8_t *body, size_t len, char ssid[33], char password[65]);

/** The field @p name of a form body decoded into @p out (at most @p max bytes and a NUL; ""
 *  when absent, *present false). The first of the same name counts. */
uint8_t owlink_web_field(const uint8_t *body, size_t len, const char *name, char *out,
                         size_t max, bool *present);

/** @p text as a number: 1 to 10 ASCII digits (leading zeros allowed), at most @p max. */
bool owlink_web_number(const char *text, uint32_t max, uint32_t *value);

/** A network of the page's list. */
typedef struct
{
  char ssid[33];
  int16_t rssi_dbm;
  bool open;
  uint8_t channel; /* the strongest entry's (the page doesn't show it) */
} owlink_web_net_t;

/** A field's type. */
#define OWLINK_PROV_FIELD_TEXT 0U
#define OWLINK_PROV_FIELD_PASSWORD 1U
#define OWLINK_PROV_FIELD_NUMBER 2U     /* ASCII digits only */
#define OWLINK_PROV_FIELD_CHECKBOX 3U   /* "1" or "0" */

/** One of the setup page's fields (the application's, static). docs/provisioning.md#fields */
typedef struct
{
  const char *key;         /**< the store's key: 1 to 15 bytes of a-z 0-9 _ */
  const char *label;       /**< shown; NULL: the key */
  uint8_t type;            /**< OWLINK_PROV_FIELD_* */
  uint8_t max_len;         /**< 1 to 63 */
  bool required;           /**< not on a checkbox */
  const char *placeholder; /**< NULL: none */
} owlink_prov_field_t;

/** The page's texts, in the application's array (docs/provisioning.md#texts); each entry NULL
 *  or past its count is English. Only appended to. */
typedef enum
{
  OWLINK_PROV_TEXT_LANG,
  OWLINK_PROV_TEXT_INTRO,
  OWLINK_PROV_TEXT_NONE_FOUND,
  OWLINK_PROV_TEXT_NETWORK,
  OWLINK_PROV_TEXT_OTHER,
  OWLINK_PROV_TEXT_NETWORK_NAME,
  OWLINK_PROV_TEXT_PASSWORD,
  OWLINK_PROV_TEXT_PASSWORD_HINT,
  OWLINK_PROV_TEXT_SHOW_PASSWORD,
  OWLINK_PROV_TEXT_OPEN,
  OWLINK_PROV_TEXT_CONNECT,
  OWLINK_PROV_TEXT_SAVE_SETTINGS,
  OWLINK_PROV_TEXT_SCAN_AGAIN,
  OWLINK_PROV_TEXT_SAVED_NETWORKS,
  OWLINK_PROV_TEXT_UP,
  OWLINK_PROV_TEXT_DOWN,
  OWLINK_PROV_TEXT_FORGET,
  OWLINK_PROV_TEXT_FORGET_ALL,
  OWLINK_PROV_TEXT_MORE_BEFORE,
  OWLINK_PROV_TEXT_MORE_AFTER,
  OWLINK_PROV_TEXT_JOINING_BEFORE,
  OWLINK_PROV_TEXT_JOINING_AFTER,
  OWLINK_PROV_TEXT_TAKES,
  OWLINK_PROV_TEXT_CONNECTED_BEFORE,
  OWLINK_PROV_TEXT_AS,
  OWLINK_PROV_TEXT_SAVED,
  OWLINK_PROV_TEXT_UNSAVED,
  OWLINK_PROV_TEXT_CLOSES,
  OWLINK_PROV_TEXT_FAILED_BEFORE,
  OWLINK_PROV_TEXT_TRY_AGAIN,
  OWLINK_PROV_TEXT_NOTHING_YET,
  OWLINK_PROV_TEXT_BACK,
  OWLINK_PROV_TEXT_SETTINGS_SAVED,
  OWLINK_PROV_TEXT_FINAL_AFTER,
  OWLINK_PROV_TEXT_GOES_AWAY,
  OWLINK_PROV_TEXT_NOT_TRIED,
  OWLINK_PROV_TEXT_NOT_SAVED,
  OWLINK_PROV_TEXT_CONFIRM,
  OWLINK_PROV_TEXT_ERASE,
  OWLINK_PROV_TEXT_MALFORMED,
  OWLINK_PROV_TEXT_TOO_LONG,
  OWLINK_PROV_TEXT_NO_NAME,
  OWLINK_PROV_TEXT_TRYING,
  OWLINK_PROV_TEXT_BUSY,
  OWLINK_PROV_TEXT_NOT_VALID,
  OWLINK_PROV_TEXT_NO_OPEN,
  OWLINK_PROV_TEXT_TIMEOUT,
  OWLINK_PROV_TEXT_ENDED,
  OWLINK_PROV_TEXT_LIST_CHANGED,
  OWLINK_PROV_TEXT_REQUIRED,
  OWLINK_PROV_TEXT_FIELD_LONG,
  OWLINK_PROV_TEXT_DIGITS,
  OWLINK_PROV_TEXT_NOT_TEXT,
  OWLINK_PROV_TEXT_STORE_FAILED,
  OWLINK_PROV_TEXT_COUNT
} owlink_prov_text_t;

/** The longest text, in bytes. */
#define OWLINK_PROV_TEXT_MAX 256U

/** The English text of @p id ("" past the end). */
const char *owlink_web_english(uint8_t id);

/** What every page shares, kept once by the handler. */
typedef struct
{
  const char *const *text; /**< the application's texts; NULL: English */
  uint8_t text_count;
  const char *title;       /**< NULL: "Wi-Fi setup" */
  const char *accent;      /**< CSS colours; NULL: the built-in blues */
  const char *accent_dark;
  const char *logo_svg;    /**< NULL: none; written as given */
  const owlink_prov_field_t *fields;
  uint8_t field_count;
  uint32_t tok;            /**< the network forms' per-boot token */
#if OWLINK_PROV_FIELDS_MAX > 0
  const char *values[OWLINK_PROV_FIELDS_MAX]; /**< each field's live value; NULL: none */
#endif
} owlink_web_site_t;

/** Responses. */
#define OWLINK_WEB_PAGE_SETUP 1U    /* 200: the setup page */
#define OWLINK_WEB_PAGE_STATUS 2U   /* 200: the try's state, refreshing */
#define OWLINK_WEB_PAGE_FINAL 3U    /* 200: joining; this setup network goes away */
#define OWLINK_WEB_PAGE_REFUSED 4U  /* 200: why the request was refused */
#define OWLINK_WEB_PAGE_TO_STATUS 5U /* 303 to /status */
#define OWLINK_WEB_PAGE_TO_ROOT 6U  /* 303 to / */
#define OWLINK_WEB_PAGE_PORTAL 7U   /* 302 to http://<access point>/ */
#define OWLINK_WEB_PAGE_BAD 8U      /* 400 */
#define OWLINK_WEB_PAGE_NOT_FOUND 9U /* 404, no body: an icon the page hasn't */
#define OWLINK_WEB_PAGE_CONFIRM 10U /* 200: an erase asked to be confirmed */

/** The status page's outcomes. */
#define OWLINK_WEB_OUT_NONE 0U
#define OWLINK_WEB_OUT_TRYING 1U
#define OWLINK_WEB_OUT_SAVED 2U
#define OWLINK_WEB_OUT_UNSAVED 3U
#define OWLINK_WEB_OUT_FAILED 4U
#define OWLINK_WEB_OUT_SETTINGS 5U /* the settings were saved */

/** The setup page's parts (owlink_web_page_t.flags). */
#define OWLINK_WEB_F_BUTTONS 0x01U /* the saved networks' buttons */
#define OWLINK_WEB_F_FIELDS 0x02U  /* the fields */
#define OWLINK_WEB_F_SAVE 0x04U    /* Save settings */

/** A network action (the confirmation page's). */
#define OWLINK_WEB_ACT_UP 1U
#define OWLINK_WEB_ACT_DOWN 2U
#define OWLINK_WEB_ACT_FORGET 3U
#define OWLINK_WEB_ACT_CLEAR 4U

/** A response's inputs, fixed when it begins. */
typedef struct
{
  uint8_t kind;
  uint8_t ip[4];          /**< the access point's address (PORTAL) */
  uint16_t port;          /**< its HTTP port (PORTAL: shown when not 80) */
  const owlink_web_net_t *nets; /**< SETUP: the list, unchanged while the response is sent */
  uint8_t count;
  uint8_t outcome;        /**< STATUS */
  char ssid[33];          /**< STATUS, FINAL: the try's network */
  bool has_ip;            /**< STATUS: the station's address */
  uint8_t sta_ip[4];
  const char *why;        /**< STATUS (failed), REFUSED: a static text, when why_id is 0 */
  const owlink_web_site_t *site;  /**< NULL: the built-in page */
  const owlink_network_t *saved;  /**< SETUP: the saved list shown */
  uint8_t saved_count;            /**< the names shown */
  uint8_t saved_more;             /**< SETUP: how many more ("and K more") */
  uint32_t seq;                   /**< SETUP, CONFIRM: the list's sequence */
  uint8_t flags;                  /**< SETUP: OWLINK_WEB_F_* */
  uint8_t action;                 /**< CONFIRM: OWLINK_WEB_ACT_FORGET or _CLEAR */
  uint8_t row;                    /**< CONFIRM: the network (forget) */
  uint8_t why_id;                 /**< STATUS, REFUSED: a text; 0 (never a reason): why */
  uint8_t lead;                   /**< REFUSED: OWLINK_PROV_TEXT_NOT_SAVED; else "not tried" */
  uint8_t field;                  /**< REFUSED: the field it is about, plus 1; 0: none */
} owlink_web_page_t;

/** The bytes of @p page from @p offset into @p out (at most @p cap); *total: its whole size.
 *  *body: its body's size, counted when 0 and kept by the caller for the next pieces. */
size_t owlink_web_response(const owlink_web_page_t *page, uint8_t *out, size_t cap,
                           size_t offset, size_t *total, size_t *body);

/** A DNS query in @p msg turned into its answer in place (an A query: the access point's
 *  address, TTL 60; other types: no record); its size, 0 to ignore it. */
size_t owlink_web_dns(uint8_t *msg, size_t len, size_t cap, const uint8_t ip[4]);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_WEB_H */
