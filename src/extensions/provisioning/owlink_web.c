/**
 * @file owlink_web.c
 * @brief The setup page's HTTP request parser, form decoder, responses and DNS answers.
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

/* The headers have ended: done, or the body next (a POST's). */
static void owlink_web_headers_end(owlink_web_request_t *r)
{
  if ((r->method == OWLINK_WEB_POST) && (r->content_length > OWLINK_WEB_BODY_MAX))
  {
    r->phase = PH_BAD;
  }
  else if ((r->method == OWLINK_WEB_POST) && (r->content_length > 0U))
  {
    r->phase = PH_BODY;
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
      r->body[r->body_len] = data[i];
      r->body_len++;
      if ((uint32_t)r->body_len >= r->content_length)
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

/*---------------------------------------------------------------------------------------
 * Responses: a writer that keeps only the bytes from skip, at most cap of them.
 *-------------------------------------------------------------------------------------*/

typedef struct
{
  uint8_t *out;
  size_t cap;
  size_t skip;
  size_t pos; /* bytes produced so far, all of them */
  size_t n;   /* bytes kept in out */
} owlink_web_emit_t;

static void put_n(owlink_web_emit_t *e, const char *s, size_t len)
{
  size_t i;

  for (i = 0U; i < len; i++)
  {
    if ((e->pos >= e->skip) && (e->n < e->cap))
    {
      e->out[e->n] = (uint8_t)s[i];
      e->n++;
    }
    e->pos++;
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

static void put_head(owlink_web_emit_t *e, bool refresh)
{
  put(e, "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
         "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
  if (refresh)
  {
    put(e, "<noscript><meta http-equiv=\"refresh\" content=\"2\"></noscript>");
  }
  put(e, "<title>Wi-Fi setup</title><style>"
         ":root{color-scheme:light dark;--a:#2563eb;--l:#d1d5db;--c:#fff;--g:#f3f4f6;"
         "--t:#6b7280}@media(prefers-color-scheme:dark){:root{--a:#60a5fa;--l:#4b5563;"
         "--c:#1f2937;--g:#111827;--t:#9ca3af}}*{box-sizing:border-box}"
         "body{margin:0;padding:1rem;background:var(--g);"
         "font:16px/1.4 system-ui,-apple-system,\"Segoe UI\",Roboto,sans-serif}"
         "main{max-width:26rem;margin:0 auto;padding:1.25rem;border-radius:1rem;"
         "background:var(--c);box-shadow:0 4px 16px #0002}h1{margin:0 0 .5rem;font-size:1.4rem}"
         ".m{color:var(--t);font-size:.9rem}"
         "label{display:block;margin-top:.9rem;font-size:.9rem;font-weight:600}"
         "label.m{font-weight:400}"
         "select,input[name=other],input[name=password]{display:block;width:100%;"
         "margin-top:.35rem;padding:.7rem;border:1px solid var(--l);border-radius:.7rem;"
         "background:none;color:inherit;font:inherit;font-weight:400}input[hidden]{display:none}"
         "button,.k{display:block;width:100%;margin-top:1rem;padding:.8rem;border:0;"
         "border-radius:.7rem;background:var(--a);color:#fff;font:inherit;font-weight:600;"
         "text-align:center;text-decoration:none}"
         ".k2{border:1px solid var(--l);background:none;color:var(--a)}"
         ".s{width:2.5rem;height:2.5rem;margin:1rem auto;border:.3rem solid var(--l);"
         "border-top-color:var(--a);border-radius:50%;animation:r 1s linear infinite}"
         "@keyframes r{to{transform:rotate(1turn)}}"
         ".i{margin:.5rem 0;font-size:2.5rem;text-align:center}.ok{color:#16a34a}"
         ".no{color:#dc2626}</style></head><body><main><h1>Wi-Fi setup</h1>");
}

static void put_tail(owlink_web_emit_t *e)
{
  put(e, "</main></body></html>");
}

/* A network's choice: its name, a lock or "open", and the signal's bars (4 at -55 dBm or better,
 * then 3, 2, 1) as text, since an option holds no markup. */
static void put_option(owlink_web_emit_t *e, const owlink_web_net_t *n)
{
  static const char *const bars[4] = {"&#9602;", "&#9602;&#9604;", "&#9602;&#9604;&#9606;",
                                      "&#9602;&#9604;&#9606;&#9608;"};
  uint8_t level = (n->rssi_dbm >= -55) ? 3U : (n->rssi_dbm >= -65) ? 2U
                : (n->rssi_dbm >= -75) ? 1U : 0U;

  put(e, "<option value=\"");
  put_html(e, n->ssid);
  put(e, "\">");
  put_html(e, n->ssid);
  put(e, n->open ? " &middot; open &middot; " : " &middot; &#128274; &middot; ");
  put(e, bars[level]);
  put(e, "</option>");
}

static void put_setup(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  uint8_t i;

  put_head(e, false);
  if (p->count > 0U)
  {
    put(e, "<p class=\"m\">Choose the network this device should join.</p>"
           "<form method=\"post\" action=\"/save\"><label>Network<select name=\"ssid\" "
           "onchange=\"this.form.other.hidden=this.value!=''\">");
    for (i = 0U; i < p->count; i++)
    {
      put_option(e, &p->nets[i]);
    }
    put(e, "<option value=\"\">Other network&hellip;</option></select></label>"
           "<input name=\"other\" placeholder=\"Network name\" maxlength=\"32\" "
           "autocapitalize=\"none\" autocomplete=\"off\" hidden>");
  }
  else
  {
    put(e, "<p class=\"m\">No networks found nearby: type the name of the network this "
           "device should join, or scan again.</p><form method=\"post\" action=\"/save\">"
           "<label>Network<input name=\"other\" placeholder=\"Network name\" "
           "maxlength=\"32\" autocapitalize=\"none\" autocomplete=\"off\" required></label>");
  }
  put(e, "<label>Password<input name=\"password\" type=\"password\" maxlength=\"64\" "
         "autocomplete=\"off\" placeholder=\"Empty for an open network\"></label>"
         "<label class=\"m\"><input type=\"checkbox\" onchange=\"this.form.password.type="
         "this.checked?'text':'password'\"> Show password</label>"
         "<button>Connect</button></form><a class=\"k k2\" href=\"/scan\">Scan again</a>");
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

static void put_status(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, p->outcome == OWLINK_WEB_OUT_TRYING);
  if (p->outcome == OWLINK_WEB_OUT_TRYING)
  {
    put(e, "<div class=\"s\"></div><p>Joining <b>");
    put_html(e, p->ssid);
    put(e, "</b>&hellip;</p><p class=\"m\">This takes up to half a minute.</p>");
    put_poll(e);
  }
  else if ((p->outcome == OWLINK_WEB_OUT_SAVED) || (p->outcome == OWLINK_WEB_OUT_UNSAVED))
  {
    put(e, "<p class=\"i ok\">&#10003;</p><p>Connected to <b>");
    put_html(e, p->ssid);
    put(e, "</b>");
    if (p->has_ip)
    {
      put(e, " as ");
      put_ip(e, p->sta_ip);
    }
    put(e, (p->outcome == OWLINK_WEB_OUT_SAVED) ? ", and saved." : ", but not saved.");
    put(e, "</p><p class=\"m\">This setup network closes shortly; you can close this "
           "page.</p>");
  }
  else if (p->outcome == OWLINK_WEB_OUT_FAILED)
  {
    put(e, "<p class=\"i no\">&#10007;</p><p>Couldn't join <b>");
    put_html(e, p->ssid);
    put(e, "</b>: ");
    put_html(e, (p->why != NULL) ? p->why : "failed");
    put(e, ".</p><a class=\"k\" href=\"/\">Try again</a>");
  }
  else
  {
    put(e, "<p>No network tried yet.</p><a class=\"k\" href=\"/\">Back</a>");
  }
  if (p->outcome != OWLINK_WEB_OUT_TRYING)
  {
    put_tail(e);
  }
}

static void put_final(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, false);
  put(e, "<div class=\"s\"></div><p>Joining <b>");
  put_html(e, p->ssid);
  put(e, "</b>.</p><p class=\"m\">This setup network goes away now. If it comes back, the "
         "network didn't work: join it again.</p>");
  put_tail(e);
}

static void put_refused(owlink_web_emit_t *e, const owlink_web_page_t *p)
{
  put_head(e, false);
  put(e, "<p class=\"i no\">&#10007;</p><p>Not tried: ");
  put_html(e, (p->why != NULL) ? p->why : "refused");
  put(e, ".</p><a class=\"k\" href=\"/\">Back</a>");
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
                           size_t offset, size_t *total)
{
  owlink_web_emit_t count = {NULL, 0U, 0U, 0U, 0U};
  owlink_web_emit_t e;
  size_t body_len;

  put_body(&count, page);
  body_len = count.pos;

  e.out = out;
  e.cap = cap;
  e.skip = offset;
  e.pos = 0U;
  e.n = 0U;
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
  put_body(&e, page);
  *total = e.pos;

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
