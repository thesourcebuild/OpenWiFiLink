/**
 * @file owlink_web.h
 * @brief The setup page's HTTP and DNS: a request parsed as a stream, the form decoded, every
 *        response written from fixed inputs at any offset, and DNS answers that point every name
 *        at the access point.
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

#ifdef __cplusplus
extern "C" {
#endif

/** The longest path and Host kept; a longer one is cut and marked. */
#define OWLINK_WEB_PATH_MAX 64U
#define OWLINK_WEB_HOST_MAX 64U
/** The longest request or header line, and the longest body (both: 400). */
#define OWLINK_WEB_LINE_MAX 256U
#define OWLINK_WEB_BODY_MAX 512U

/** Methods. */
#define OWLINK_WEB_GET 1U
#define OWLINK_WEB_POST 2U
#define OWLINK_WEB_OTHER 3U

/** owlink_web_feed(): not complete yet, complete, or malformed (answered 400). */
#define OWLINK_WEB_REQ_MORE 0U
#define OWLINK_WEB_REQ_DONE 1U
#define OWLINK_WEB_REQ_BAD 2U

/** A request as it arrives (one per connection): only what the routes need. */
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
  uint16_t body_len;
  uint8_t body[OWLINK_WEB_BODY_MAX];
} owlink_web_request_t;

/** A fresh request. */
void owlink_web_request_reset(owlink_web_request_t *r);

/** Bytes in; *used: how many it took (it stops at the request's end). */
uint8_t owlink_web_feed(owlink_web_request_t *r, const uint8_t *data, size_t len, size_t *used);

/** owlink_web_form(): the form's outcome. */
#define OWLINK_WEB_FORM_OK 0U
#define OWLINK_WEB_FORM_BAD 1U     /* a bad escape or a %00 */
#define OWLINK_WEB_FORM_LONG 2U    /* a field over its limit */
#define OWLINK_WEB_FORM_NO_SSID 3U /* no ssid, or an empty one */

/** The form's ssid (a listed network; none chosen: the typed "other") and password (absent:
 *  "") decoded into terminated text. */
uint8_t owlink_web_form(const uint8_t *body, size_t len, char ssid[33], char password[65]);

/** A network of the page's list. */
typedef struct
{
  char ssid[33];
  int16_t rssi_dbm;
  bool open;
  uint8_t channel; /* the strongest entry's (the page doesn't show it) */
} owlink_web_net_t;

/** Responses. */
#define OWLINK_WEB_PAGE_SETUP 1U    /* 200: the setup page */
#define OWLINK_WEB_PAGE_STATUS 2U   /* 200: the try's state, refreshing */
#define OWLINK_WEB_PAGE_FINAL 3U    /* 200: joining; this setup network goes away */
#define OWLINK_WEB_PAGE_REFUSED 4U  /* 200: why the network was refused */
#define OWLINK_WEB_PAGE_TO_STATUS 5U /* 303 to /status */
#define OWLINK_WEB_PAGE_TO_ROOT 6U  /* 303 to / */
#define OWLINK_WEB_PAGE_PORTAL 7U   /* 302 to http://<access point>/ */
#define OWLINK_WEB_PAGE_BAD 8U      /* 400 */
#define OWLINK_WEB_PAGE_NOT_FOUND 9U /* 404, no body: an icon the page hasn't */

/** The status page's outcomes. */
#define OWLINK_WEB_OUT_NONE 0U
#define OWLINK_WEB_OUT_TRYING 1U
#define OWLINK_WEB_OUT_SAVED 2U
#define OWLINK_WEB_OUT_UNSAVED 3U
#define OWLINK_WEB_OUT_FAILED 4U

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
  const char *why;        /**< STATUS (failed), REFUSED: a static text */
} owlink_web_page_t;

/** The bytes of @p page from @p offset into @p out (at most @p cap); *total: its whole size. */
size_t owlink_web_response(const owlink_web_page_t *page, uint8_t *out, size_t cap,
                           size_t offset, size_t *total);

/** A DNS query in @p msg turned into its answer in place (an A query: the access point's
 *  address, TTL 60; other types: no record); its size, 0 to ignore it. */
size_t owlink_web_dns(uint8_t *msg, size_t len, size_t cap, const uint8_t ip[4]);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_WEB_H */
