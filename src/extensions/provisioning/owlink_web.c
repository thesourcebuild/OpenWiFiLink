/**
 * @file owlink_web.c
 * @brief The setup page's HTTP request parser, form decoders, texts, responses and DNS answers.
 *
 * A response is written from fixed inputs by one writer that can start at any offset and stop
 * at any size, so nothing is buffered: owlink_prov.c asks for the next piece at each poll.
 *
 * SPDX-License-Identifier: MIT
 */

#include "extensions/provisioning/owlink_web.h"

#include <string.h>

/* The request's phases. */
#define PH_METHOD 0U
#define PH_PATH 1U
#define PH_VERSION 2U
#define PH_NAME 3U
#define PH_VALUE 4U
#define PH_SKIP 5U /* the rest of a header line that isn't kept */
#define PH_BODY 6U
#define PH_DONE 7U
#define PH_BAD 8U

/* The header names kept. */
#define NAME_HOST 0x01U
#define NAME_LENGTH 0x02U

static const char owlink_web_host_name[] = "host";
static const char owlink_web_length_name[] = "content-length";

void owlink_web_request_reset(owlink_web_request_t *r)
{
  (void)memset(r, 0, sizeof(*r));
  r->phase = PH_METHOD;
}

static char owlink_web_lower(char c)
{
  return ((c >= 'A') && (c <= 'Z')) ? (char)(c - 'A' + 'a') : c;
}

/* The headers have ended: done, or the body next (a POST's; past the buffer it is only read). */
static void owlink_web_headers_end(owlink_web_request_t *r)
{
  if ((r->method == OWLINK_WEB_POST) && (r->content_length > 0U))
  {
    r->phase = PH_BODY;
    r->body_long = (r->content_length > OWLINK_WEB_BODY_MAX);
  }
  else
  {
    r->phase = PH_DONE;
  }
}

/* A header line's name byte. */
static void owlink_web_name(owlink_web_request_t *r, char c)
{
  if (c == ':')
  {
    r->which = 0U;
    if (((r->name_match & NAME_HOST) != 0U) &&
        (r->name_len == (uint8_t)(sizeof(owlink_web_host_name) - 1U)))
    {
      r->which = NAME_HOST;
      r->has_host = true;
      r->host_len = 0U;
      r->host_long = false;
    }
    else if (((r->name_match & NAME_LENGTH) != 0U) &&
             (r->name_len == (uint8_t)(sizeof(owlink_web_length_name) - 1U)))
    {
      r->which = NAME_LENGTH;
      r->content_length = 0U;
    }
    else
    {
      /* Another header: its value isn't kept. */
    }
    r->value_started = false;
    r->phase = (r->which != 0U) ? PH_VALUE : PH_SKIP;
  }
  else
  {
    char lc = owlink_web_lower(c);

    if ((r->name_len >= (uint8_t)(sizeof(owlink_web_host_name) - 1U)) ||
        (lc != owlink_web_host_name[r->name_len]))
    {
      r->name_match = (uint8_t)(r->name_match & ~(unsigned int)NAME_HOST);
    }
    if ((r->name_len >= (uint8_t)(sizeof(owlink_web_length_name) - 1U)) ||
        (lc != owlink_web_length_name[r->name_len]))
    {
      r->name_match = (uint8_t)(r->name_match & ~(unsigned int)NAME_LENGTH);
    }
    if (r->name_len < 255U)
    {
      r->name_len++;
    }
  }
}

/* A kept header's value byte (not the line's end). */
static void owlink_web_value(owlink_web_request_t *r, char c)
{
  bool space = (c == ' ') || (c == '\t') || (c == '\r');

  if (!r->value_started && space)
  {
    /* Leading space. */
  }
  else if (r->which == NAME_HOST)
  {
    r->value_started = true;
    if (!space)
    {
      if (r->host_len < OWLINK_WEB_HOST_MAX)
      {
        r->host[r->host_len] = c;
        r->host_len++;
        r->host[r->host_len] = '\0';
      }
      else
      {
        r->host_long = true;
      }
    }
  }
  else
  {
    r->value_started = true;
    if ((c >= '0') && (c <= '9'))
    {
      r->content_length = (r->content_length > 100000U)
                              ? r->content_length
                              : ((r->content_length * 10U) + (uint32_t)(c - '0'));
    }
    else if (!space)
    {
      r->phase = PH_BAD;
    }
    else
    {
      /* Trailing space. */
    }
  }
}

/* One byte of the request line or the headers. */
static void owlink_web_line_byte(owlink_web_request_t *r, char c)
{
  if (c == '\n')
  {
    if (r->phase == PH_NAME)
    {
      /* A line without a colon: the end of the headers when empty, else ignored. */
      if (r->name_len == 0U)
      {
        owlink_web_headers_end(r);
      }
    }
    else if ((r->phase == PH_METHOD) || (r->phase == PH_PATH) || (r->phase == PH_VERSION))
    {
      r->phase = ((r->phase == PH_METHOD) || (r->method_len == 0U)) ? PH_BAD : PH_NAME;
    }
    else
    {
      r->phase = PH_NAME;
    }
    if ((r->phase == PH_NAME) || (r->phase == PH_BODY) || (r->phase == PH_DONE))
    {
      r->line_len = 0U;
      r->name_len = 0U;
      r->name_match = NAME_HOST | NAME_LENGTH;
    }
  }
  else
  {
    r->line_len++;
    if (r->line_len > OWLINK_WEB_LINE_MAX)
    {
      r->phase = PH_BAD;
    }
    else if (r->phase == PH_METHOD)
    {
      if (c == ' ')
      {
        r->method = (strcmp(r->method_text, "GET") == 0)    ? OWLINK_WEB_GET
                    : (strcmp(r->method_text, "POST") == 0) ? OWLINK_WEB_POST
                                                            : OWLINK_WEB_OTHER;
        r->phase = (r->method_len > 0U) ? PH_PATH : PH_BAD;
      }
      else if (r->method_len < (uint8_t)(sizeof(r->method_text) - 1U))
      {
        r->method_text[r->method_len] = c;
        r->method_len++;
        r->method_text[r->method_len] = '\0';
      }
      else
      {
        r->phase = PH_BAD;
      }
    }
    else if (r->phase == PH_PATH)
    {
      if (c == ' ')
      {
        r->phase = PH_VERSION;
      }
      else if (c == '\r')
      {
        /* HTTP/0.9: no version; the line ends next. */
      }
      else if (r->path_len < OWLINK_WEB_PATH_MAX)
      {
        r->path[r->path_len] = c;
        r->path_len++;
        r->path[r->path_len] = '\0';
      }
      else
      {
        r->path_long = true;
      }
    }
    else if (r->phase == PH_NAME)
    {
      if (c != '\r')
      {
        owlink_web_name(r, c);
      }
    }
    else if (r->phase == PH_VALUE)
    {
      owlink_web_value(r, c);
    }
    else
    {
      /* PH_VERSION, PH_SKIP: the rest of the line. */
    }
  }
}

uint8_t owlink_web_feed(owlink_web_request_t *r, const uint8_t *data, size_t len, size_t *used)
{
  size_t i = 0U;

  while ((i < len) && (r->phase != PH_DONE) && (r->phase != PH_BAD))
  {
    if (r->phase == PH_BODY)
    {
      if (!r->body_long)
      {
        r->body[r->body_len] = data[i];
        r->body_len++;
      }
      r->body_seen++;
      if (r->body_seen >= r->content_length)
      {
        r->phase = PH_DONE;
      }
    }
    else
    {
      owlink_web_line_byte(r, (char)data[i]);
    }
    i++;
  }
  *used = i;

  return (r->phase == PH_DONE)  ? OWLINK_WEB_REQ_DONE
         : (r->phase == PH_BAD) ? OWLINK_WEB_REQ_BAD
                                : OWLINK_WEB_REQ_MORE;
}

/* A hex digit's value, or -1. */
static int owlink_web_hex(uint8_t c)
{
  int v = -1;

  if ((c >= (uint8_t)'0') && (c <= (uint8_t)'9'))
  {
    v = (int)c - '0';
  }
  else if ((c >= (uint8_t)'a') && (c <= (uint8_t)'f'))
  {
    v = (int)c - 'a' + 10;
  }
  else if ((c >= (uint8_t)'A') && (c <= (uint8_t)'F'))
  {
    v = (int)c - 'A' + 10;
  }
  else
  {
    /* Not a hex digit. */
  }

  return v;
}

/* One field's value, decoded into @p out (at most @p max bytes). */
static uint8_t owlink_web_decode(const uint8_t *v, size_t len, char *out, size_t max)
{
  uint8_t outcome = OWLINK_WEB_FORM_OK;
  size_t n = 0U;
  size_t i = 0U;

  while ((outcome == OWLINK_WEB_FORM_OK) && (i < len))
  {
    uint8_t c = v[i];

    if (c == (uint8_t)'+')
    {
      c = (uint8_t)' ';
    }
    else if (c == (uint8_t)'%')
    {
      int hi = ((i + 1U) < len) ? owlink_web_hex(v[i + 1U]) : -1;
      int lo = ((i + 2U) < len) ? owlink_web_hex(v[i + 2U]) : -1;

      if ((hi < 0) || (lo < 0) || ((hi == 0) && (lo == 0)))
      {
        outcome = OWLINK_WEB_FORM_BAD; /* a bad escape, or a NUL */
      }
      else
      {
        c = (uint8_t)(((unsigned int)hi << 4) | (unsigned int)lo);
      }
      i += 2U;
    }
    else
    {
      /* A plain byte. */
    }
    if (outcome == OWLINK_WEB_FORM_OK)
    {
      if (n < max)
      {
        out[n] = (char)c;
        n++;
      }
      else
      {
        outcome = OWLINK_WEB_FORM_LONG;
      }
    }
    i++;
  }
  out[n] = '\0';

  return outcome;
}

uint8_t owlink_web_form(const uint8_t *body, size_t len, char ssid[33], char password[65])
{
  uint8_t outcome = OWLINK_WEB_FORM_OK;
  uint8_t other_outcome = OWLINK_WEB_FORM_OK;
  char other[33];
  size_t at = 0U;

  ssid[0] = '\0';
  password[0] = '\0';
  other[0] = '\0';
  while ((outcome == OWLINK_WEB_FORM_OK) && (at < len))
  {
    size_t end = at;
    size_t eq;

    while ((end < len) && (body[end] != (uint8_t)'&'))
    {
      end++;
    }
    eq = at;
    while ((eq < end) && (body[eq] != (uint8_t)'='))
    {
      eq++;
    }
    if (eq < end)
    {
      size_t name_len = eq - at;

      if ((name_len == 4U) && (memcmp(&body[at], "ssid", 4U) == 0))
      {
        outcome = owlink_web_decode(&body[eq + 1U], end - eq - 1U, ssid, 32U);
      }
      else if ((name_len == 8U) && (memcmp(&body[at], "password", 8U) == 0))
      {
        outcome = owlink_web_decode(&body[eq + 1U], end - eq - 1U, password, 64U);
      }
      else if ((name_len == 5U) && (memcmp(&body[at], "other", 5U) == 0))
      {
        other_outcome = owlink_web_decode(&body[eq + 1U], end - eq - 1U, other, 32U);
      }
      else
      {
        /* Another field: ignored. */
      }
    }
    at = end + 1U;
  }
  if ((outcome == OWLINK_WEB_FORM_OK) && (ssid[0] == '\0'))
  {
    /* No listed network chosen: the typed one, whose field only counts now. */
    outcome = other_outcome;
    if (outcome == OWLINK_WEB_FORM_OK)
    {
      (void)memcpy(ssid, other, sizeof(other));
    }
  }
  if ((outcome == OWLINK_WEB_FORM_OK) && (ssid[0] == '\0'))
  {
    outcome = OWLINK_WEB_FORM_NO_SSID;
  }

  return outcome;
}

uint8_t owlink_web_field(const uint8_t *body, size_t len, const char *name, char *out,
                         size_t max, bool *present)
{
  uint8_t outcome = OWLINK_WEB_FORM_OK;
  size_t name_len = strlen(name);
  size_t at = 0U;

  out[0] = '\0';
  *present = false;
  while (!*present && (at < len))
  {
    size_t end = at;
    size_t eq;

    while ((end < len) && (body[end] != (uint8_t)'&'))
    {
      end++;
    }
    eq = at;
    while ((eq < end) && (body[eq] != (uint8_t)'='))
    {
      eq++;
    }
    if ((eq < end) && ((eq - at) == name_len) && (memcmp(&body[at], name, name_len) == 0))
    {
      *present = true;
      outcome = owlink_web_decode(&body[eq + 1U], end - eq - 1U, out, max);
    }
    at = end + 1U;
  }

  return outcome;
}

bool owlink_web_number(const char *text, uint32_t max, uint32_t *value)
{
  uint32_t v = 0U;
  size_t n = 0U;
  bool ok = (text != NULL);

  while (ok && (text[n] != '\0'))
  {
    char c = text[n];

    ok = (n < 10U) && (c >= '0') && (c <= '9');
    if (ok)
    {
      uint32_t d = (uint32_t)(c - '0');

      ok = (d <= max) && (v <= ((max - d) / 10U));
      if (ok)
      {
        v = (v * 10U) + d;
      }
    }
    n++;
  }
  ok = ok && (n >= 1U);
  if (ok)
  {
    *value = v;
  }

  return ok;
}

/*---------------------------------------------------------------------------------------
 * The English texts (UTF-8)
 *-------------------------------------------------------------------------------------*/

static const char *const owlink_web_texts[OWLINK_PROV_TEXT_COUNT] = {
    "en",
    "Choose the network this device should join.",
    "No networks found nearby: type the name of the network this device should join, or scan "
    "again.",
    "Network",
    "Other network\xE2\x80\xA6",
    "Network name",
    "Password",
    "Empty for an open network",
    "Show password",
    "open",
    "Connect",
    "Save settings",
    "Scan again",
    "Saved networks",
    "Up",
    "Down",
    "Forget",
    "Forget all",
    "and ",
    " more",
    "Joining ",
    "\xE2\x80\xA6",
    "This takes up to half a minute.",
    "Connected to ",
    " as ",
    ", and saved.",
    ", but not saved.",
    "This setup network closes shortly; you can close this page.",
    "Couldn't join ",
    "Try again",
    "No network tried yet.",
    "Back",
    "Settings saved.",
    ".",
    "This setup network goes away now. If it comes back, the network didn't work: join it "
    "again.",
    "Not tried: ",
    "Not saved: ",
    "This erases every saved network, the configuration and the settings.",
    "Erase",
    "the form was malformed",
    "a field is too long",
    "no network name",
    "busy: a network is being tried",
    "busy, try again",
    "not a valid network",
    "this device can't join an open network",
    "not joined in time",
    "setup ended",
    "the list changed",
    "required",
    "too long",
    "digits only",
    "not valid text",
    "the store failed"};

const char *owlink_web_english(uint8_t id)
{
  return (id < (uint8_t)OWLINK_PROV_TEXT_COUNT) ? owlink_web_texts[id] : "";
}

/*---------------------------------------------------------------------------------------
 * Responses: a writer that keeps only the bytes from skip, at most cap of them.
 *-------------------------------------------------------------------------------------*/

typedef struct
{
  uint8_t *out;
  size_t cap;
  size_t skip;
  size_t pos;  /* bytes produced so far, all of them */
  size_t n;    /* bytes kept in out */
  bool stop;   /* past the header: nothing more once out is full */
} owlink_web_emit_t;

static void put_n(owlink_web_emit_t *e, const char *s, size_t len)
{
  size_t i = 0U;

  while ((i < len) && !(e->stop && (e->n >= e->cap)))
  {
    if ((e->pos >= e->skip) && (e->n < e->cap))
    {
      e->out[e->n] = (uint8_t)s[i];
      e->n++;
    }
    e->pos++;
    i++;
  }
}

static void put(owlink_web_emit_t *e, const char *s)
{
  put_n(e, s, strlen(s));
}

static void put_u32(owlink_web_emit_t *e, uint32_t v)
{
  char text[10];
  size_t at = sizeof(text);

  do
  {
    at--;
    text[at] = (char)('0' + (int)(v % 10U));
    v /= 10U;
  } while (v > 0U);
  put_n(e, &text[at], sizeof(text) - at);
}

static void put_ip(owlink_web_emit_t *e, const uint8_t ip[4])
{
  size_t i;

  for (i = 0U; i < 4U; i++)
  {
    if (i > 0U)
    {
      put(e, ".");
    }
    put_u32(e, ip[i]);
  }
}

/* Text for HTML: & < > " ' escaped. */
static void put_html(owlink_web_emit_t *e, const char *s)
{
  size_t i;

  for (i = 0U; s[i] != '\0'; i++)
  {
    char c = s[i];

    if (c == '&')
    {
      put(e, "&amp;");
    }
    else if (c == '<')
    {
      put(e, "&lt;");
    }
    else if (c == '>')
    {
      put(e, "&gt;");
    }
    else if (c == '"')
    {
      put(e, "&quot;");
    }
    else if (c == '\'')
    {
      put(e, "&#39;");
    }
    else
    {
      put_n(e, &c, 1U);
    }
  }
}

/* A text: the application's when it gave one, else English; escaped. */
static void put_text(owlink_web_emit_t *e, const owlink_web_page_t *p, uint8_t id)
{
  const owlink_web_site_t *site = p->site;
  const char *text = owlink_web_english(id);

  if ((site != NULL) && (site->text != NULL) && (id < site->text_count) &&
      (site->text[id] != NULL))
  {
    text = site->text[id];
  }
  put_html(e, text);
}

static void put_title(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_html(e, ((p->site != NULL) && (p->site->title != NULL)) ? p->site->title : "Wi-Fi setup");
}

static void put_head(owlink_web_emit_t *e, const owlink_web_page_t *p, bool refresh)
{
  const owlink_web_site_t *site = p->site;
  const char *accent = ((site != NULL) && (site->accent != NULL)) ? site->accent : "#2563eb";
  const char *dark = ((site != NULL) && (site->accent != NULL)) ? site->accent : "#60a5fa";

  if ((site != NULL) && (site->accent_dark != NULL))
  {
    dark = site->accent_dark;
  }
  put(e, "<!DOCTYPE html><html lang=\"");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_LANG);
  put(e, "\"><head><meta charset=\"utf-8\">"
         "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
  if (refresh)
  {
    put(e, "<noscript><meta http-equiv=\"refresh\" content=\"2\"></noscript>");
  }
  put(e, "<title>");
  put_title(e, p);
  put(e, "</title><style>:root{color-scheme:light dark;--a:");
  put(e, accent);
  put(e, ";--l:#d1d5db;--c:#fff;--g:#f3f4f6;--t:#6b7280}@media(prefers-color-scheme:dark){"
         ":root{--a:");
  put(e, dark);
  put(e, ";--l:#4b5563;--c:#1f2937;--g:#111827;--t:#9ca3af}}*{box-sizing:border-box}"
         "body{margin:0;padding:1rem;background:var(--g);"
         "font:16px/1.4 system-ui,-apple-system,\"Segoe UI\",Roboto,sans-serif}"
         "main{max-width:26rem;margin:0 auto;padding:1.25rem;border-radius:1rem;"
         "background:var(--c);box-shadow:0 4px 16px #0002}h1{margin:0 0 .5rem;font-size:1.4rem}"
         ".m{color:var(--t);font-size:.9rem}"
         "label{display:block;margin-top:.9rem;font-size:.9rem;font-weight:600}"
         "label.m{font-weight:400}"
         "select,input:not([type=checkbox]){display:block;width:100%;"
         "margin-top:.35rem;padding:.7rem;border:1px solid var(--l);border-radius:.7rem;"
         "background:none;color:inherit;font:inherit;font-weight:400}input[hidden]{display:none}"
         "button,.k{display:block;width:100%;margin-top:1rem;padding:.8rem;border:0;"
         "border-radius:.7rem;background:var(--a);color:#fff;font:inherit;font-weight:600;"
         "text-align:center;text-decoration:none}"
         ".k2{border:1px solid var(--l);background:none;color:var(--a)}"
         "ul.n{list-style:none;margin:.4rem 0 0;padding:0}"
         "ul.n li{padding:.35rem 0;border-top:1px solid var(--l)}"
         "ul.n form{display:flex;align-items:center;gap:.4rem}"
         "ul.n span{flex:1;overflow-wrap:anywhere}"
         "ul.n button{width:auto;margin:0;padding:.35rem .6rem;font-size:.85rem}"
         ".logo{text-align:center}.logo svg{max-width:100%;max-height:4rem}"
         ".s{width:2.5rem;height:2.5rem;margin:1rem auto;border:.3rem solid var(--l);"
         "border-top-color:var(--a);border-radius:50%;animation:r 1s linear infinite}"
         "@keyframes r{to{transform:rotate(1turn)}}"
         ".i{margin:.5rem 0;font-size:2.5rem;text-align:center}.ok{color:#16a34a}"
         ".no{color:#dc2626}</style></head><body><main>");
  if ((site != NULL) && (site->logo_svg != NULL))
  {
    put(e, "<div class=\"logo\">");
    put(e, site->logo_svg); /* the application's own markup, as given */
    put(e, "</div>");
  }
  put(e, "<h1>");
  put_title(e, p);
  put(e, "</h1>");
}

static void put_tail(owlink_web_emit_t *e)
{
  put(e, "</main></body></html>");
}

/* A network's choice: its name, a lock or "open", and the signal's bars (4 at -55 dBm or better,
 * then 3, 2, 1) as text, since an option holds no markup. */
static void put_option(owlink_web_emit_t *e, const owlink_web_page_t *p, const owlink_web_net_t *n)
{
  static const char *const bars[4] = {"\xE2\x96\x82", "\xE2\x96\x82\xE2\x96\x84",
                                      "\xE2\x96\x82\xE2\x96\x84\xE2\x96\x86",
                                      "\xE2\x96\x82\xE2\x96\x84\xE2\x96\x86\xE2\x96\x88"};
  uint8_t level = (n->rssi_dbm >= -55) ? 3U : (n->rssi_dbm >= -65) ? 2U
                : (n->rssi_dbm >= -75) ? 1U : 0U;

  put(e, "<option value=\"");
  put_html(e, n->ssid);
  put(e, "\">");
  put_html(e, n->ssid);
  put(e, " \xC2\xB7 ");
  if (n->open)
  {
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_OPEN);
  }
  else
  {
    put(e, "\xF0\x9F\x94\x92");
  }
  put(e, " \xC2\xB7 ");
  put(e, bars[level]);
  put(e, "</option>");
}

/* A hidden input. */
static void put_hidden(owlink_web_emit_t *e, const char *name, uint32_t value)
{
  put(e, "<input type=\"hidden\" name=\"");
  put(e, name);
  put(e, "\" value=\"");
  put_u32(e, value);
  put(e, "\">");
}

static uint32_t page_tok(const owlink_web_page_t *p)
{
  return (p->site != NULL) ? p->site->tok : 0U;
}

/* The saved networks: names, and with the buttons a form per row, then Forget all. */
static void put_saved(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  bool buttons = ((p->flags & OWLINK_WEB_F_BUTTONS) != 0U);
  uint8_t i;

  put(e, "<p class=\"m\">");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_SAVED_NETWORKS);
  put(e, "</p><ul class=\"n\">");
  for (i = 0U; i < p->saved_count; i++)
  {
    if (buttons)
    {
      put(e, "<li><form method=\"post\" action=\"/networks\"><span>");
      put_html(e, p->saved[i].ssid);
      put(e, "</span>");
      put_hidden(e, "i", i);
      put_hidden(e, "seq", p->seq);
      put_hidden(e, "tok", page_tok(p));
      if (i > 0U)
      {
        put(e, "<button name=\"action\" value=\"up\">");
        put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_UP);
        put(e, "</button>");
      }
      if ((i + 1U) < p->saved_count)
      {
        put(e, "<button name=\"action\" value=\"down\">");
        put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_DOWN);
        put(e, "</button>");
      }
      put(e, "<button name=\"action\" value=\"forget\">");
      put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_FORGET);
      put(e, "</button></form></li>");
    }
    else
    {
      put(e, "<li><span>");
      put_html(e, p->saved[i].ssid);
      put(e, "</span></li>");
    }
  }
  if (p->saved_more > 0U)
  {
    put(e, "<li class=\"m\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_MORE_BEFORE);
    put_u32(e, p->saved_more);
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_MORE_AFTER);
    put(e, "</li>");
  }
  put(e, "</ul>");
  if (buttons)
  {
    put(e, "<form method=\"post\" action=\"/networks\">"
           "<input type=\"hidden\" name=\"action\" value=\"clear\">");
    put_hidden(e, "tok", page_tok(p));
    put(e, "<button class=\"k2\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_FORGET_ALL);
    put(e, "</button></form>");
  }
}

#if OWLINK_PROV_FIELDS_MAX > 0
/* The fields, prefilled with their live values (never a password's). */
static void put_fields(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  const owlink_web_site_t *site = p->site;
  uint8_t i;

  for (i = 0U; (i < site->field_count) && (i < OWLINK_PROV_FIELDS_MAX); i++)
  {
    const owlink_prov_field_t *f = &site->fields[i];
    const char *label = (f->label != NULL) ? f->label : f->key;
    const char *value = site->values[i];

    if (f->type == OWLINK_PROV_FIELD_CHECKBOX)
    {
      put(e, "<label class=\"m\"><input type=\"checkbox\" name=\"f");
      put_u32(e, i);
      put(e, "\" value=\"1\"");
      if ((value != NULL) && (strcmp(value, "1") == 0))
      {
        put(e, " checked");
      }
      put(e, "> ");
      put_html(e, label);
      put(e, "</label>");
    }
    else
    {
      put(e, "<label>");
      put_html(e, label);
      put(e, "<input name=\"f");
      put_u32(e, i);
      put(e, (f->type == OWLINK_PROV_FIELD_PASSWORD) ? "\" type=\"password\"" : "\" type=\"text\"");
      if (f->type == OWLINK_PROV_FIELD_NUMBER)
      {
        put(e, " inputmode=\"numeric\" pattern=\"[0-9]*\"");
      }
      put(e, " maxlength=\"");
      put_u32(e, f->max_len);
      put(e, "\"");
      if ((value != NULL) && (f->type != OWLINK_PROV_FIELD_PASSWORD))
      {
        put(e, " value=\"");
        put_html(e, value);
        put(e, "\"");
      }
      if (f->placeholder != NULL)
      {
        put(e, " placeholder=\"");
        put_html(e, f->placeholder);
        put(e, "\"");
      }
      if (f->required && ((f->type != OWLINK_PROV_FIELD_PASSWORD) || (value == NULL)))
      {
        put(e, " required");
      }
      put(e, " autocomplete=\"off\"></label>");
    }
  }
}
#endif

static void put_setup(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  uint8_t i;

  put_head(e, p, false);
  if (p->saved_count > 0U)
  {
    put_saved(e, p);
  }
  if (p->count > 0U)
  {
    put(e, "<p class=\"m\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_INTRO);
    put(e, "</p><form method=\"post\" action=\"/save\"><label>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_NETWORK);
    put(e, "<select name=\"ssid\" onchange=\"this.form.other.hidden=this.value!=''\">");
    for (i = 0U; i < p->count; i++)
    {
      put_option(e, p, &p->nets[i]);
    }
    put(e, "<option value=\"\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_OTHER);
    put(e, "</option></select></label><input name=\"other\" placeholder=\"");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_NETWORK_NAME);
    put(e, "\" maxlength=\"32\" autocapitalize=\"none\" autocomplete=\"off\" hidden>");
  }
  else
  {
    put(e, "<p class=\"m\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_NONE_FOUND);
    put(e, "</p><form method=\"post\" action=\"/save\"><label>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_NETWORK);
    put(e, "<input name=\"other\" placeholder=\"");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_NETWORK_NAME);
    put(e, "\" maxlength=\"32\" autocapitalize=\"none\" autocomplete=\"off\" required></label>");
  }
  put(e, "<label>");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_PASSWORD);
  put(e, "<input name=\"password\" type=\"password\" maxlength=\"64\" autocomplete=\"off\" "
         "placeholder=\"");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_PASSWORD_HINT);
  put(e, "\"></label><label class=\"m\"><input type=\"checkbox\" onchange=\"this.form.password."
         "type=this.checked?'text':'password'\"> ");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_SHOW_PASSWORD);
  put(e, "</label>");
#if OWLINK_PROV_FIELDS_MAX > 0
  if (((p->flags & OWLINK_WEB_F_FIELDS) != 0U) && (p->site != NULL))
  {
    put_fields(e, p);
  }
#endif
  put(e, "<button>");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_CONNECT);
  put(e, "</button>");
  if ((p->flags & OWLINK_WEB_F_SAVE) != 0U)
  {
    put(e, "<button class=\"k2\" name=\"save\" value=\"1\" formnovalidate>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_SAVE_SETTINGS);
    put(e, "</button>");
  }
  put(e, "</form><a class=\"k k2\" href=\"/scan\">");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_SCAN_AGAIN);
  put(e, "</a>");
  put_tail(e);
}

/* While trying: /status fetched every 2 s (4 s at most each), the card replaced until the outcome
 * comes, so a fetch a join held up is tried again instead of leaving the page frozen. */
static void put_poll(owlink_web_emit_t *e)
{
  put(e, "</main><script>function p(){var c=new AbortController(),t=setTimeout(function(){"
         "c.abort()},4000);fetch('/status',{cache:'no-store',signal:c.signal}).then("
         "function(r){return r.text()}).then(function(h){var m=new DOMParser()."
         "parseFromString(h,'text/html').querySelector('main');clearTimeout(t);if(m){"
         "document.querySelector('main').innerHTML=m.innerHTML}if(!m||m.querySelector('.s')){"
         "setTimeout(p,2000)}}).catch(function(){clearTimeout(t);setTimeout(p,2000)})}"
         "setTimeout(p,2000)</script></body></html>");
}

/* A reason: the page's text, or its static text, or @p fallback. */
static void put_why(owlink_web_emit_t *e, const owlink_web_page_t *p, const char *fallback)
{
  if ((p->why_id > 0U) && (p->why_id < (uint8_t)OWLINK_PROV_TEXT_COUNT))
  {
    put_text(e, p, p->why_id);
  }
  else
  {
    put_html(e, (p->why != NULL) ? p->why : fallback);
  }
}

static void put_status(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, p, p->outcome == OWLINK_WEB_OUT_TRYING);
  if (p->outcome == OWLINK_WEB_OUT_TRYING)
  {
    put(e, "<div class=\"s\"></div><p>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_JOINING_BEFORE);
    put(e, "<b>");
    put_html(e, p->ssid);
    put(e, "</b>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_JOINING_AFTER);
    put(e, "</p><p class=\"m\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_TAKES);
    put(e, "</p>");
    put_poll(e);
  }
  else if ((p->outcome == OWLINK_WEB_OUT_SAVED) || (p->outcome == OWLINK_WEB_OUT_UNSAVED))
  {
    put(e, "<p class=\"i ok\">\xE2\x9C\x93</p><p>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_CONNECTED_BEFORE);
    put(e, "<b>");
    put_html(e, p->ssid);
    put(e, "</b>");
    if (p->has_ip)
    {
      put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_AS);
      put_ip(e, p->sta_ip);
    }
    put_text(e, p, (p->outcome == OWLINK_WEB_OUT_SAVED) ? (uint8_t)OWLINK_PROV_TEXT_SAVED
                                                        : (uint8_t)OWLINK_PROV_TEXT_UNSAVED);
    put(e, "</p><p class=\"m\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_CLOSES);
    put(e, "</p>");
  }
  else if (p->outcome == OWLINK_WEB_OUT_FAILED)
  {
    put(e, "<p class=\"i no\">\xE2\x9C\x97</p><p>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_FAILED_BEFORE);
    put(e, "<b>");
    put_html(e, p->ssid);
    put(e, "</b>: ");
    put_why(e, p, "failed");
    put(e, ".</p><a class=\"k\" href=\"/\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_TRY_AGAIN);
    put(e, "</a>");
  }
  else if (p->outcome == OWLINK_WEB_OUT_SETTINGS)
  {
    put(e, "<p class=\"i ok\">\xE2\x9C\x93</p><p>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_SETTINGS_SAVED);
    put(e, "</p><p class=\"m\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_CLOSES);
    put(e, "</p>");
  }
  else
  {
    put(e, "<p>");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_NOTHING_YET);
    put(e, "</p><a class=\"k\" href=\"/\">");
    put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_BACK);
    put(e, "</a>");
  }
  if (p->outcome != OWLINK_WEB_OUT_TRYING)
  {
    put_tail(e);
  }
}

static void put_final(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, p, false);
  put(e, "<div class=\"s\"></div><p>");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_JOINING_BEFORE);
  put(e, "<b>");
  put_html(e, p->ssid);
  put(e, "</b>");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_FINAL_AFTER);
  put(e, "</p><p class=\"m\">");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_GOES_AWAY);
  put(e, "</p>");
  put_tail(e);
}

static void put_refused(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, p, false);
  put(e, "<p class=\"i no\">\xE2\x9C\x97</p><p>");
  put_text(e, p, (p->lead == (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED)
                     ? (uint8_t)OWLINK_PROV_TEXT_NOT_SAVED
                     : (uint8_t)OWLINK_PROV_TEXT_NOT_TRIED);
  if ((p->field > 0U) && (p->site != NULL) && (p->site->fields != NULL) &&
      (p->field <= p->site->field_count))
  {
    const owlink_prov_field_t *f = &p->site->fields[p->field - 1U];

    put_html(e, (f->label != NULL) ? f->label : f->key);
    put(e, ": ");
  }
  put_why(e, p, "refused");
  put(e, ".</p><a class=\"k\" href=\"/\">");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_BACK);
  put(e, "</a>");
  put_tail(e);
}

static void put_confirm(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, p, false);
  put(e, "<p>");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_CONFIRM);
  put(e, "</p><form method=\"post\" action=\"/networks\"><input type=\"hidden\" name=\"action\" "
         "value=\"");
  put(e, (p->action == OWLINK_WEB_ACT_FORGET) ? "forget" : "clear");
  put(e, "\">");
  if (p->action == OWLINK_WEB_ACT_FORGET)
  {
    put_hidden(e, "i", p->row);
    put_hidden(e, "seq", p->seq);
  }
  put_hidden(e, "tok", page_tok(p));
  put(e, "<input type=\"hidden\" name=\"confirm\" value=\"1\"><button>");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_ERASE);
  put(e, "</button></form><a class=\"k k2\" href=\"/\">");
  put_text(e, p, (uint8_t)OWLINK_PROV_TEXT_BACK);
  put(e, "</a>");
  put_tail(e);
}

static void put_body(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  if (p->kind == OWLINK_WEB_PAGE_SETUP)
  {
    put_setup(e, p);
  }
  else if (p->kind == OWLINK_WEB_PAGE_STATUS)
  {
    put_status(e, p);
  }
  else if (p->kind == OWLINK_WEB_PAGE_FINAL)
  {
    put_final(e, p);
  }
  else if (p->kind == OWLINK_WEB_PAGE_REFUSED)
  {
    put_refused(e, p);
  }
  else if (p->kind == OWLINK_WEB_PAGE_CONFIRM)
  {
    put_confirm(e, p);
  }
  else if (p->kind == OWLINK_WEB_PAGE_BAD)
  {
    put(e, "Bad request");
  }
  else
  {
    /* The redirects and the 404: no body. */
  }
}

static void put_location(owlink_web_emit_t *e, const owlink_web_page_t *p, const char *path)
{
  put(e, "Location: ");
  if (p->kind == OWLINK_WEB_PAGE_PORTAL)
  {
    put(e, "http://");
    put_ip(e, p->ip);
    if (p->port != 80U)
    {
      put(e, ":");
      put_u32(e, p->port);
    }
  }
  put(e, path);
  put(e, "\r\n");
}

size_t owlink_web_response(const owlink_web_page_t *page, uint8_t *out, size_t cap,
                           size_t offset, size_t *total, size_t *body)
{
  owlink_web_emit_t e;
  size_t body_len = *body;
  size_t header_len;

  if (body_len == 0U)
  {
    owlink_web_emit_t count = {NULL, 0U, 0U, 0U, 0U, false};

    put_body(&count, page);
    body_len = count.pos;
    *body = body_len;
  }

  e.out = out;
  e.cap = cap;
  e.skip = offset;
  e.pos = 0U;
  e.n = 0U;
  e.stop = false;
  if (page->kind == OWLINK_WEB_PAGE_PORTAL)
  {
    put(&e, "HTTP/1.0 302 Found\r\n");
    put_location(&e, page, "/");
  }
  else if (page->kind == OWLINK_WEB_PAGE_TO_STATUS)
  {
    put(&e, "HTTP/1.0 303 See Other\r\n");
    put_location(&e, page, "/status");
  }
  else if (page->kind == OWLINK_WEB_PAGE_TO_ROOT)
  {
    put(&e, "HTTP/1.0 303 See Other\r\n");
    put_location(&e, page, "/");
  }
  else if (page->kind == OWLINK_WEB_PAGE_BAD)
  {
    put(&e, "HTTP/1.0 400 Bad Request\r\nContent-Type: text/plain\r\n");
  }
  else if (page->kind == OWLINK_WEB_PAGE_NOT_FOUND)
  {
    put(&e, "HTTP/1.0 404 Not Found\r\n");
  }
  else
  {
    put(&e, "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
            "Cache-Control: no-store\r\n");
  }
  put(&e, "Connection: close\r\nContent-Length: ");
  put_u32(&e, (uint32_t)body_len);
  put(&e, "\r\n\r\n");
  header_len = e.pos;
  e.stop = true; /* the body: nothing more once out is full */
  put_body(&e, page);
  *total = header_len + body_len;

  return e.n;
}

/*---------------------------------------------------------------------------------------
 * DNS
 *-------------------------------------------------------------------------------------*/

size_t owlink_web_dns(uint8_t *msg, size_t len, size_t cap, const uint8_t ip[4])
{
  size_t result = 0U;
  size_t at = 12U;
  bool ok = (len >= 12U) && ((msg[2] & 0x80U) == 0U) && ((msg[2] & 0x78U) == 0U) &&
            (((msg[4] != 0U) || (msg[5] != 0U)));

  /* The first question's name: labels of 1 to 63 bytes, no pointers, ended by 0. */
  while (ok && (at < len) && (msg[at] != 0U))
  {
    ok = (msg[at] <= 63U) && ((at - 12U) < 255U);
    at += (size_t)msg[at] + 1U;
  }
  ok = ok && (at < len) && ((at + 5U) <= len);
  if (ok)
  {
    size_t end = at + 5U; /* the name's 0, the type, the class */
    bool answer = (msg[at + 1U] == 0U) && (msg[at + 2U] == 1U) && (msg[at + 3U] == 0U) &&
                  (msg[at + 4U] == 1U);
    size_t size = end + (answer ? 16U : 0U);

    if (size <= cap)
    {
      msg[2] = (uint8_t)(0x84U | (msg[2] & 0x01U)); /* a response, authoritative, RD kept */
      msg[3] = 0U;                                  /* no recursion, no error */
      msg[4] = 0U;
      msg[5] = 1U;
      msg[6] = 0U;
      msg[7] = answer ? 1U : 0U;
      (void)memset(&msg[8], 0, 4U);
      if (answer)
      {
        static const uint8_t rr[12] = {0xC0U, 0x0CU, 0x00U, 0x01U, 0x00U, 0x01U,
                                       0x00U, 0x00U, 0x00U, 0x3CU, 0x00U, 0x04U};

        (void)memcpy(&msg[end], rr, sizeof(rr));
        (void)memcpy(&msg[end + 12U], ip, 4U);
      }
      result = size;
    }
  }

  return result;
}
