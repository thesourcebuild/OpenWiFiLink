/**
 * @file owlink_prov.h
 * @brief Provisioning: a person gives the device a network, from a phone through its own access
 *        point and setup page, or from a computer through Improv over serial. The device tries
 *        it, and saves it through the store only when it joins.
 *
 * A handler of its own, polled right after owlink_poll() in the same task: it drives the manager
 * only through its public functions, and nothing in it blocks but a save. Sessions, tries, the
 * rules for the manager and every platform: docs/provisioning.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PROV_H
#define OWLINK_PROV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "owlink.h"
#include "extensions/storage/owlink_store.h"
#include "extensions/provisioning/owlink_dhcpd.h"
#include "extensions/provisioning/owlink_improv.h"
#include "extensions/provisioning/owlink_web.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The library's version, Improv's default firmware version. */
#define OWLINK_PROV_VERSION "0.15.0"

/** The saved networks' buttons (Up, Down, Forget): a build-wide define, 1 or 0 (0: one list
 *  buffer, the saved list shown by name only). docs/provisioning.md#the-switches */
#ifndef OWLINK_PROV_NETWORK_EDIT
#define OWLINK_PROV_NETWORK_EDIT 1
#endif
#if (OWLINK_PROV_NETWORK_EDIT != 0) && (OWLINK_PROV_NETWORK_EDIT != 1)
#error "OWLINK_PROV_NETWORK_EDIT must be 0 or 1"
#endif
#define OWLINK_PROV_LISTS (1U + (unsigned int)OWLINK_PROV_NETWORK_EDIT)

/** Connections the setup page serves at once; the most networks its list shows. */
#define OWLINK_PROV_WEB_SLOTS 3U
#define OWLINK_PROV_SCAN_MAX 16U
/** Improv's input buffer, and its reply queue's entries. */
#define OWLINK_PROV_INPUT_MAX 300U
#define OWLINK_PROV_REPLY_MAX 8U
/** A UDP datagram's buffer (DNS, DHCP). */
#define OWLINK_PROV_UDP_MAX 600U

/** The handler's state. docs/provisioning.md#sessions-and-tries */
typedef enum
{
  OWLINK_PROV_OFF = 0,  /**< no session; Improv still listens */
  OWLINK_PROV_STOPPING, /**< a session asked for: waiting for the manager to stop */
  OWLINK_PROV_ACTIVE,   /**< a session: the access point and the page up, waiting */
  OWLINK_PROV_TRYING,   /**< a network received, the manager joining it */
  OWLINK_PROV_LINGER    /**< it joined: the access point stays a while for the page */
} owlink_prov_state_t;

/** Why a session began: NONE for a try Improv began outside one. */
typedef enum
{
  OWLINK_PROV_REASON_NONE = 0,
  OWLINK_PROV_REASON_APP,         /**< owlink_prov_start() */
  OWLINK_PROV_REASON_CANT_CONNECT /**< no connection for cant_connect_ms */
} owlink_prov_reason_t;

/** Why a try failed. */
typedef enum
{
  OWLINK_PROV_FAIL_NONE = 0,
  OWLINK_PROV_FAIL_JOIN,     /**< the manager's failure on it (its reason and raw code) */
  OWLINK_PROV_FAIL_TIMEOUT,  /**< not joined within the try's timeout */
  OWLINK_PROV_FAIL_REFUSED,  /**< the manager refused it (the result) */
  OWLINK_PROV_FAIL_ABANDONED /**< the session ended during the try */
} owlink_prov_fail_t;

/** The handler's events. */
typedef enum
{
  OWLINK_PROV_EVENT_STARTED = 0, /**< a session began (reason) */
  OWLINK_PROV_EVENT_TRYING,      /**< a network is tried (ssid) */
  OWLINK_PROV_EVENT_SAVED,       /**< it joined and was saved */
  OWLINK_PROV_EVENT_CONNECTED,   /**< it joined but wasn't saved (result: the store's) */
  OWLINK_PROV_EVENT_FAILED,      /**< it didn't join (fail, reason, raw, result) */
  OWLINK_PROV_EVENT_STOPPED,     /**< a session ended, always last (result) */
  OWLINK_PROV_EVENT_VALUES,      /**< the page's values were saved, or not (result) */
  OWLINK_PROV_EVENT_NETWORKS     /**< the saved networks were changed, or not (result) */
} owlink_prov_event_id_t;

/** An event, raised from owlink_prov_poll() only. */
typedef struct
{
  owlink_prov_event_id_t id;
  owlink_prov_reason_t reason; /**< STARTED */
  const char *ssid;            /**< TRYING to FAILED: the network tried (never a password) */
  owlink_prov_fail_t fail;     /**< FAILED */
  owlink_reason_t join_reason; /**< FAILED, JOIN: the manager's reason */
  int32_t raw;                 /**< FAILED, JOIN: its raw code */
  owlink_result_t result;      /**< FAILED, REFUSED; CONNECTED: the store's; STOPPED */
  bool saved;                  /**< SAVED: true */
} owlink_prov_event_t;

/** A check of the fields' values, in field order: NULL to accept, else a static message shown
 *  for field *bad (left as it was: no field). Called from owlink_prov_poll(); never blocks. */
typedef const char *(*owlink_prov_check_fn)(void *user, const char *const values[], uint8_t count,
                                             uint8_t *bad);

/** The event hook: called from owlink_prov_poll(); it may call start, stop and improv_input. */
typedef void (*owlink_prov_event_cb_t)(const owlink_prov_event_t *event, void *user);

/** The setup page's network interface. docs/provisioning.md#the-web-server-dns-and-dhcp */
typedef struct
{
  void *ctx;
  uint16_t http_port; /**< the TCP port it binds (80) */
  bool (*open)(void *ctx, const uint8_t ip[4], bool dhcp);
  void (*close)(void *ctx);
  int32_t (*accept)(void *ctx); /**< a connection's slot, or -1 */
  int32_t (*recv)(void *ctx, int32_t slot, uint8_t *buf, size_t len); /**< >0, 0, <0 ended */
  int32_t (*send)(void *ctx, int32_t slot, const uint8_t *data, size_t len); /**< bytes taken */
  void (*end)(void *ctx, int32_t slot);
  int32_t (*ended)(void *ctx, int32_t slot); /**< 1 closed, 0 closing; NULL: doesn't report */
  int32_t (*udp_recv)(void *ctx, uint16_t service, uint8_t *buf, size_t len, uint8_t from[4],
                      uint16_t *from_port); /**< length, 0 none, -1 didn't fit */
  bool (*udp_send)(void *ctx, uint16_t service, const uint8_t to[4], uint16_t to_port,
                   const uint8_t *data, size_t len);
} owlink_prov_net_t;

/** The platform's access point. docs/provisioning.md#the-provisioning-port */
typedef struct
{
  void *ctx;
  bool (*ap_start)(void *ctx, const char *ssid, const char *password, uint8_t channel);
  void (*ap_stop)(void *ctx);
  void (*ap_address)(void *ctx, uint8_t ip[4]);
  void (*mac)(void *ctx, uint8_t mac[6]);
  const char *chip;             /**< Improv's device info: "RP2040", "ESP32-S3" */
  bool ap_with_sta;             /**< the station can join while the access point runs */
  bool dhcp;                    /**< the handler runs the DHCP server (the Pico SDK's port) */
  const owlink_prov_net_t *net; /**< the setup page's network interface */
} owlink_prov_port_t;

/** Improv's serial port, the application's choice. docs/provisioning.md#the-improv-serial-port */
typedef struct
{
  void *ctx;
  bool (*write)(void *ctx, const uint8_t *data, size_t len); /**< whole or nothing, no wait */
  size_t (*read)(void *ctx, uint8_t *buf, size_t len); /**< bytes there now; NULL: fed instead */
} owlink_prov_serial_t;

/** The configuration. docs/provisioning.md#configuration */
typedef struct
{
  const char *ap_ssid;     /**< NULL: OpenWiFiLink-XXXX, from the station's MAC */
  const char *ap_password; /**< NULL: an open access point; else 8 to 63 bytes, WPA2 */
  uint8_t ap_channel;      /**< 0: the platform's default */
  bool web;                /**< the access point and the setup page (true) */
  bool improv;             /**< Improv over serial (true) */
  uint32_t cant_connect_ms; /**< a session after this long without a connection (0: off) */
  uint32_t timeout_ms;     /**< a session ends after this long without a network (0: none) */
  uint32_t try_timeout_ms; /**< a try's limit (30000; 28000 at most for Improv's) */
  uint32_t ap_linger_ms;   /**< the access point after a try joins (15000) */
  uint32_t poll_period_ms; /**< the poll's wait while there is work (50) */
  bool start_on_give_back; /**< a give-back also starts the manager (true) */
  const char *device_name;      /**< Improv; NULL: "OpenWiFiLink" */
  const char *firmware_name;    /**< Improv; NULL: "OpenWiFiLink" */
  const char *firmware_version; /**< Improv; NULL: the library's version */
  const char *url;              /**< Improv's redirect after a try joins; NULL: none */
  const owlink_prov_field_t *fields; /**< the page's fields, saved in the store; NULL: none */
  uint8_t field_count;               /**< 0 to OWLINK_PROV_FIELDS_MAX */
  owlink_prov_check_fn check;        /**< NULL: none */
  void *check_user;
  const char *page_title;            /**< NULL: "Wi-Fi setup"; at most 48 bytes */
  const char *accent;                /**< a CSS colour; NULL: the built-in blue */
  const char *accent_dark;           /**< in dark mode; NULL: accent */
  const char *logo_svg;              /**< "<svg" to "</svg>", 2048 bytes at most; NULL: none */
  const char *const *text;           /**< text_count texts by owlink_prov_text_t; NULL: English */
  uint8_t text_count;
} owlink_prov_config_t;

/** Called once, right after the handler initialised the manager itself. */
typedef void (*owlink_prov_ready_fn)(owlink_t *m, void *user);

/** What the handler works with. docs/provisioning.md#the-setup */
typedef struct
{
  owlink_t *m;                     /**< initialised, or not yet when nothing is saved */
  const owlink_port_t *port;       /**< the manager's: its init, its scan and its clock */
  const owlink_config_t *config;   /**< for the manager's init (NULL: the defaults) */
  const owlink_network_t *networks; /**< the list the manager was initialised with */
  const owlink_bssid_t *bssids;
  size_t count;                    /**< 0 exactly when the manager isn't initialised */
  owlink_store_t *store;           /**< opened by the application; NULL: none */
  const owlink_prov_port_t *prov_port;
  const owlink_prov_serial_t *serial; /**< NULL: no Improv */
  const owlink_prov_config_t *cfg;    /**< NULL: owlink_prov_config_defaults()'s */
  owlink_prov_ready_fn ready;
  void *ready_user;
} owlink_prov_setup_t;

/** A copy of the handler's status. docs/provisioning.md#status */
typedef struct
{
  owlink_prov_state_t state;
  owlink_prov_reason_t reason;
  char ssid[OWLINK_SSID_MAX_LEN + 1U]; /**< the latest network tried */
  owlink_prov_fail_t fail;             /**< the latest try's failure (NONE: none) */
  owlink_reason_t fail_reason;
  int32_t fail_raw;
  owlink_result_t fail_result;
  bool saved;                   /**< the latest network that joined was saved */
  owlink_result_t store_result; /**< and the store's result */
  uint8_t scan_count;
  uint8_t requests_owed; /**< manager requests not yet taken (a lock refused them) */
  uint8_t improv_state;
} owlink_prov_status_t;

/* Internal: the handler's parts. Applications never touch them. */
typedef struct
{
  char ssid[OWLINK_SSID_MAX_LEN + 1U];
  char password[OWLINK_PASSWORD_MAX_LEN + 1U];
  owlink_network_t net;
  owlink_bssid_t bssid;
} owlink_prov_cand_t;

typedef struct
{
  uint8_t op;
  const owlink_network_t *networks;
  const owlink_bssid_t *bssids;
  size_t count;
} owlink_prov_req_t;

typedef struct
{
  uint8_t state;
  uint32_t t0;      /* accepted, its first byte, or the response begun */
  uint32_t end_t;   /* end() called */
  size_t sent;
  size_t total;
  size_t body;      /* the response's body size, once counted */
  int8_t list;      /* the handler's list its page reads; -1: none */
  uint8_t act;      /* a write marked at routing, run once the request is read */
  uint8_t act_i;
  uint32_t act_seq;
  owlink_web_page_t page;
} owlink_prov_slot_t;

typedef struct
{
  uint8_t kind;
  uint8_t value; /* a state, an error, or a command */
  uint8_t reply; /* the command's number; 0: none */
  uint8_t next;  /* a scan reply's next entry */
} owlink_prov_out_t;

/** The handler (static, the application's). */
typedef struct
{
  bool initialised;
  owlink_t *m;
  owlink_port_t port;
  const owlink_config_t *mgr_config;
  const owlink_network_t *setup_networks;
  const owlink_bssid_t *setup_bssids;
  size_t setup_count;
  owlink_store_t *store;
  owlink_prov_port_t pport;
  owlink_prov_serial_t serial;
  bool has_serial;
  owlink_prov_config_t cfg;
  owlink_prov_ready_fn ready;
  void *ready_user;
  owlink_prov_event_cb_t cb;
  void *cb_user;
  char ap_ssid[OWLINK_SSID_MAX_LEN + 1U];

  bool mgr_init;
  owlink_prov_state_t state;
  owlink_prov_reason_t reason;
  uint32_t session_t0;
  bool session_joined;
  bool start_req;
  bool stop_req;
  bool kept_start;
  bool cc_running;
  uint32_t cc_t0;

  owlink_prov_req_t owed[4];
  uint8_t owed_n;
  uint8_t owed_at;
  uint8_t intent;
  bool reading_ok;
  bool stopped; /* the manager counted as stopped at a reading */
  owlink_state_t mgr_state;
  bool mgr_ncp;
  uint32_t mgr_failures;
  char mgr_ssid[OWLINK_SSID_MAX_LEN + 1U];
  char mgr_failure_ssid[OWLINK_SSID_MAX_LEN + 1U];
  owlink_reason_t mgr_reason;
  int32_t mgr_raw;

  const owlink_network_t *prev_networks; /* the live list: given back, and shown */
  const owlink_bssid_t *prev_bssids;
  size_t prev_count;
  owlink_store_data_t own[OWLINK_PROV_LISTS];
  int8_t live;      /* the own list that is live; -1: the setup's, or empty */
  bool live_stored; /* the live list came from the store */
  int8_t mgr_list;  /* the list the manager was last given (own index, or a LIST_* value) */
  bool mgr_unconfirmed; /* no reading since it was given shows the change taken */
  bool switch_pending;
  owlink_web_site_t site;
#if OWLINK_PROV_FIELDS_MAX > 0
  owlink_store_values_t values; /* the live values */
  bool values_known;
  bool try_fields;              /* the try's fields were decoded (a web try with fields) */
  char try_values[OWLINK_PROV_FIELDS_MAX][OWLINK_STORE_VALUE_MAX + 1U];
  const char *field_keys[OWLINK_PROV_FIELDS_MAX];
#endif
  owlink_web_request_t req; /* the one request being read */
  int8_t req_slot;          /* the slot reading into it; -1: free */
  uint8_t req_next;         /* the slot offered it first */

  owlink_prov_cand_t cand[2];
  uint8_t cand_next;
  uint8_t cand_cur;
  bool try_improv;
  uint8_t try_phase;
  uint32_t try_t0;
  uint32_t try_limit;
  uint32_t try_base;
  uint8_t try_retries; /* passing failures left to the manager's backoff */
  owlink_result_t try_refused;
  int8_t final_slot;
  uint32_t final_t0;
  uint32_t final_end_t;
  bool final_ending;
  bool final_done;

  owlink_prov_status_t st; /* the latest outcome, as owlink_prov_get_status() shows it */
  uint8_t outcome;         /* the status page's */
  uint8_t why_id;          /* its reason, as a text; 0: why */
  const char *why;
  uint8_t sta_ip[4];
  bool has_sta_ip;

  bool ap_up;
  bool net_open;
  bool ap_wait_scan; /* the access point waits for the session's first scan, for its channel */
  uint8_t ap_chan;   /* the channel it started on (0: the platform's default) */
  uint8_t conn_chan; /* the station's channel at its last connection this boot (0: none) */
  bool conn_seen;    /* the last reading was CONNECTED */
  uint32_t linger_ms;
  bool ap_retrying;
  uint32_t ap_retry_t0;
  uint8_t ap_ip[4];
  uint32_t linger_t0;
  owlink_prov_slot_t slots[OWLINK_PROV_WEB_SLOTS];
  owlink_dhcpd_t dhcpd;
  uint8_t udp[OWLINK_PROV_UDP_MAX];
  uint8_t dhcp_out[OWLINK_DHCPD_REPLY_SIZE];

  bool scan_want;
  bool scan_running;
  bool scan_copy;
  uint32_t scan_want_t0;
  uint32_t scan_run_t0;
  owlink_web_net_t nets[OWLINK_PROV_SCAN_MAX];
  uint8_t net_count;
  bool scan_waiting; /* an Improv 0x04 waits for the scan */
  uint32_t scan_wait_t0;

  uint8_t input[OWLINK_PROV_INPUT_MAX];
  uint16_t input_len;
  owlink_improv_parser_t parser;
  owlink_prov_out_t out[OWLINK_PROV_REPLY_MAX];
  uint8_t out_n;
  uint8_t reply_seq;
  bool refused;
  uint32_t refused_t0;
  uint8_t frame[OWLINK_IMPROV_FRAME_MAX];
} owlink_prov_t;

/** The defaults: both ways in, no can't-connect session, no timeout. */
owlink_result_t owlink_prov_config_defaults(owlink_prov_config_t *cfg);

/** Check @p setup and set up @p p (in OFF); on a refusal nothing is set up.
 *  docs/provisioning.md#owlink_prov_init */
owlink_result_t owlink_prov_init(owlink_prov_t *p, const owlink_prov_setup_t *setup);

/** Ask for a session (carried out by the next poll): nothing saved, or the application asks. */
owlink_result_t owlink_prov_start(owlink_prov_t *p);

/** Ask for the session's end (carried out by the next poll). */
owlink_result_t owlink_prov_stop(owlink_prov_t *p);

/** Run: called right after every owlink_poll(); the ms until it needs to run again. */
uint32_t owlink_prov_poll(owlink_prov_t *p);

/** Improv's bytes, when the serial port has no read(): copied, parsed by the next poll. */
owlink_result_t owlink_prov_improv_input(owlink_prov_t *p, const uint8_t *data, size_t len);

/** The event hook (NULL: none). */
owlink_result_t owlink_prov_set_event_cb(owlink_prov_t *p, owlink_prov_event_cb_t cb, void *user);

/** A copy of the status. */
owlink_result_t owlink_prov_get_status(const owlink_prov_t *p, owlink_prov_status_t *out);

/** @p key's live value (the store's, as the page shows it); NULL when absent or unknown, ""
 *  empty. From the polling task. docs/provisioning.md#fields */
const char *owlink_prov_value(const owlink_prov_t *p, const char *key);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PROV_H */
