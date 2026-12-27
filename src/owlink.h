/**
 * @file owlink.h
 * @brief Portable Wi-Fi connectivity manager: one state machine that owns the station's
 *        connection (joins, backoff with jitter, recovery, radio restarts), with a list of
 *        networks, network changes at runtime and the application's traffic check.
 *
 * C99, static memory, a bare-metal superloop or an RTOS task: call owlink_poll() and wait what
 * it returns. A port (owlink_port_t) adapts it to a Wi-Fi driver. Each function, its results
 * and rules: docs/api.md; ports, locks and wake hooks: docs/ports.md; tests: SCENARIOS.md.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_H
#define OWLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "owlink_result.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The default poll period, in ms: owlink_config_defaults(), and what owlink_poll() returns
 *  for a NULL or uninitialised manager. */
#define OWLINK_DEFAULT_POLL_PERIOD_MS 50U

/** The longest SSID, in bytes (IEEE 802.11); a longer one is OWLINK_ERR_SSID. */
#define OWLINK_SSID_MAX_LEN 32U

/** The longest password, in bytes (a WPA2 key as 64 hex digits); a longer one is
 *  OWLINK_ERR_PASSWORD. */
#define OWLINK_PASSWORD_MAX_LEN 64U

/** The most networks a list can hold; more is OWLINK_ERR_NETWORKS. */
#define OWLINK_NETWORKS_MAX 255U

/** The most entries an event history holds (owlink_set_history()); more is OWLINK_ERR_CONFIG. */
#define OWLINK_HISTORY_MAX 65535U

/** The longest internet probe path (owlink_config_t.inet_path), in bytes. */
#define OWLINK_INET_PATH_MAX 128U

/** Manager states. */
typedef enum
{
  OWLINK_STATE_IDLE = 0,   /**< not started */
  OWLINK_STATE_STARTING,   /**< waiting for the interface to come up */
  OWLINK_STATE_JOINING,    /**< association, authentication and DHCP */
  OWLINK_STATE_CONNECTED,  /**< joined with an address */
  OWLINK_STATE_RECOVERING, /**< link interrupted: the driver rejoins or renews by itself */
  OWLINK_STATE_BACKOFF,    /**< waiting before the next attempt */
  OWLINK_STATE_SCANNING,   /**< a scan before choosing the network (OWLINK_SELECT_*) */
  OWLINK_STATE_COUNT
} owlink_state_t;

/** Why the manager left a state; kept apart from the state itself. */
typedef enum
{
  OWLINK_REASON_NONE = 0,
  OWLINK_REASON_AUTH_FAILED,      /**< wrong password, or a weak signal */
  OWLINK_REASON_AP_NOT_FOUND,     /**< no access point with the SSID */
  OWLINK_REASON_ASSOC_FAILED,     /**< the access point refused the association */
  OWLINK_REASON_CONNECT_FAILED,   /**< a join failure the platform can't classify */
  OWLINK_REASON_DHCP_TIMEOUT,     /**< associated, but no address in time */
  OWLINK_REASON_JOIN_TIMEOUT,     /**< no association in time */
  OWLINK_REASON_LINK_LOST,        /**< an established link dropped */
  OWLINK_REASON_IP_LOST,          /**< the address went while the link stayed */
  OWLINK_REASON_RECOVERY_TIMEOUT, /**< the driver's own recovery did not finish */
  OWLINK_REASON_DRIVER_ERROR,     /**< the driver refused a call or the interface went off */
  OWLINK_REASON_NO_TRAFFIC,       /**< the application saw no traffic on the connection
                                       (owlink_report_no_traffic()) */
  OWLINK_REASON_ROAMING,          /**< a move to a stronger access point: never a failure */
  OWLINK_REASON_COUNT
} owlink_reason_t;

/** The station's link, as a port reports it. */
typedef enum
{
  OWLINK_LINK_OFF = 0, /**< interface not up */
  OWLINK_LINK_DOWN,    /**< up, not joined, no failure reported */
  OWLINK_LINK_JOINING, /**< joining (also the driver's own rejoin) */
  OWLINK_LINK_NO_IP,   /**< associated, no address */
  OWLINK_LINK_UP,      /**< associated with an address */
  OWLINK_LINK_FAILED,  /**< the attempt failed: see reason and raw */
  OWLINK_LINK_LEAVING  /**< leave() not finished: the next join waits (polled) for it, at most
                            leave_timeout_ms; DOWN elsewhere. docs/ports.md#writing-a-port */
} owlink_link_t;

/** A port's link reading. */
typedef struct
{
  owlink_link_t link;
  /** FAILED: the failure. JOINING: a failure this attempt met while the platform retries,
   *  the result if the join times out. Else NONE. docs/ports.md#the-link-reading */
  owlink_reason_t reason;
  int32_t raw;                   /**< the platform's own code, shown in the status lines */
} owlink_link_status_t;

/** One network: its SSID and password (NULL for an open network). The strings are kept as
 *  pointers, so they must stay as they are while the manager uses them. */
typedef struct
{
  const char *ssid;
  const char *password;
} owlink_network_t;

/** A network's access point, by its MAC address (owlink_init_networks_bssid()); all zero: any
 *  access point. */
typedef struct
{
  uint8_t addr[6];
} owlink_bssid_t;

/** One result of a scan, from the port's buffer (owlink_get_scan_entry()). */
typedef struct
{
  char ssid[OWLINK_SSID_MAX_LEN + 1U]; /**< terminated; "" for a hidden network */
  uint8_t bssid[6];
  int16_t rssi_dbm;
  uint8_t channel;
  bool open; /**< no password needed */
} owlink_scan_entry_t;

/** A port's scan, as scan_poll() reports it. */
typedef enum
{
  OWLINK_SCAN_RUNNING = 0,
  OWLINK_SCAN_DONE,
  OWLINK_SCAN_FAILED
} owlink_scan_poll_t;

/** A port's probe, as probe_read() (health), dns_read() or http_read() (internet) reports it. */
typedef enum
{
  OWLINK_PROBE_RUNNING = 0, /**< no answer yet (also an abandoned probe) */
  OWLINK_PROBE_OK,          /**< the echo came back, or the server answered (with its code) */
  OWLINK_PROBE_FAILED       /**< it couldn't be sent, or the port gave up on it (with a code) */
} owlink_probe_read_t;

/** How the next network is chosen (owlink_config_t.select). docs/api.md#owlink_config_t */
typedef enum
{
  OWLINK_SELECT_ORDER = 0, /**< list order (the default) */
  OWLINK_SELECT_STRONGEST, /**< a scan first: the networks seen, strongest first */
  OWLINK_SELECT_SEEN,      /**< a scan first: the networks seen, in list order */
  OWLINK_SELECT_COUNT
} owlink_select_t;

/** Where roaming may move (owlink_config_t.roam_scope). docs/api.md#roaming */
typedef enum
{
  OWLINK_ROAM_SAME_SSID = 0, /**< another access point of the network in use (the default) */
  OWLINK_ROAM_LIST,          /**< also another network of the list that isn't cooling */
  OWLINK_ROAM_COUNT
} owlink_roam_t;

/** The internet probe's kind (owlink_config_t.inet_kind). docs/api.md#internet-probe */
typedef enum
{
  OWLINK_INET_DNS = 0, /**< a DNS query for inet_host's address (the default) */
  OWLINK_INET_HTTP,    /**< an HTTP GET of inet_path from inet_host, passing on inet_status */
  OWLINK_INET_COUNT
} owlink_inet_t;

/** What the internet probe says (owlink_status_t.inet_state). */
typedef enum
{
  OWLINK_INTERNET_UNKNOWN = 0, /**< not CONNECTED, or no pass and not yet the limit */
  OWLINK_INTERNET_OK,          /**< a probe passed, and not inet_failures failed since */
  OWLINK_INTERNET_DOWN         /**< inet_failures failed in a row, no pass since */
} owlink_internet_t;

/** An internet probe, as dns_start() and http_start() get it. docs/ports.md#internet-probes */
typedef struct
{
  uint8_t dns_server[4]; /**< 0.0.0.0: the station's own DNS server, resolved by the port */
  const char *host;      /**< the name (DNS), or the server (HTTP: a name or a strict IPv4) */
  const char *path;      /**< HTTP: the path to GET */
  uint16_t port;         /**< HTTP: the TCP port */
  uint32_t timeout_ms;   /**< the port closes the probe at this deadline; the core times it too */
} owlink_inet_probe_t;

/** Connection details for display. */
typedef struct
{
  bool has_ip;
  uint8_t ip[4]; /**< in network order: ip[0] is the first number */
  bool has_rssi;
  int16_t rssi_dbm;
  bool has_channel;
  uint8_t channel;
  bool has_bssid;
  uint8_t bssid[6]; /**< the access point the station is joined to */
} owlink_info_t;

/** The lock hook (owlink_set_lock()): @p lock true takes it (waiting), false gives it back;
 *  true when done. OpenRTOSAL's rtosal_<rtos>_lock fits. docs/ports.md#writing-a-port */
typedef bool (*owlink_lock_fn_t)(void *arg, bool lock);

/** A wake hook, called by a port in its event context: quick, never blocking, never taking the
 *  manager's lock (so not owlink_wake()). docs/ports.md#writing-a-port */
typedef void (*owlink_wake_fn_t)(void *arg);

/** Platform port: function pointers plus a context, passed back as the first argument; called
 *  without the manager's lock. A port knows no RTOS. docs/ports.md#writing-a-port */
typedef struct
{
  void *ctx;
  /** Start a join; false when it could not start. Clears what the port kept from the
   *  previous attempt. */
  bool (*join)(void *ctx, const char *ssid, const char *password);
  /** Leave the network (also an attempt in progress); clears what the port kept. */
  void (*leave)(void *ctx);
  /** Read the link. */
  void (*link_status)(void *ctx, owlink_link_status_t *out);
  /** Power-cycle the radio (or the closest the platform offers) and bring the station
   *  interface up again. */
  void (*radio_restart)(void *ctx);
  /** Milliseconds; wraps only at 2^32. */
  uint32_t (*now_ms)(void *ctx);
  /** 32 random bits, for the backoff jitter. */
  uint32_t (*rand32)(void *ctx);
  /** Connection details; callable from any task. */
  void (*info)(void *ctx, owlink_info_t *out);
  /** True when the port can't join an open network (a NULL password): owlink_init() and
   *  owlink_set_network(s) then return OWLINK_ERR_UNSUPPORTED for one. false: it can. */
  bool no_open_networks;
  /** Optional (all three or none): start a scan, clearing the port's results; false when it
   *  couldn't start. NULL: the port can't scan. docs/ports.md#scanning */
  bool (*scan_start)(void *ctx);
  /** The scan's state, from the polling task only (the port may fill its results here). */
  owlink_scan_poll_t (*scan_poll)(void *ctx);
  /** Result @p index of the port's buffer into *out; false past the last. Any task. */
  bool (*scan_entry)(void *ctx, uint16_t index, owlink_scan_entry_t *out);
  /** Optional (both or none): send one ICMP echo to @p target (0.0.0.0: the gateway); false
   *  when no probe could be sent. @p timeout_ms for SDKs that need one. docs/ports.md#probes */
  bool (*probe_start)(void *ctx, const uint8_t target[4], uint32_t timeout_ms);
  /** The latest probe's state. Any task. */
  owlink_probe_read_t (*probe_read)(void *ctx);
  /** Optional: as join(), to the access point @p bssid, with a channel hint (0: unknown). NULL:
   *  pins and scan_bssid are refused. docs/ports.md#bssid-joins */
  bool (*join_bssid)(void *ctx, const char *ssid, const char *password, const uint8_t bssid[6],
                     uint8_t channel);
  /** Optional (both or none): start a DNS query for probe->host's address; false when it
   *  couldn't start. Never blocks. docs/ports.md#internet-probes */
  bool (*dns_start)(void *ctx, const owlink_inet_probe_t *probe);
  /** The query's state and its code, from the polling task only (it may advance the probe). */
  owlink_probe_read_t (*dns_read)(void *ctx, int32_t *code);
  /** Optional (both or none): start an HTTP GET of probe->path from probe->host, as dns_start(). */
  bool (*http_start)(void *ctx, const owlink_inet_probe_t *probe);
  /** The GET's state and its code (the status), from the polling task only, as dns_read(). */
  owlink_probe_read_t (*http_read)(void *ctx, int32_t *code);
} owlink_port_t;

/** Configuration; owlink_config_defaults() gives the defaults. docs/api.md#owlink_config_t */
typedef struct
{
  uint32_t poll_period_ms;      /**< how often the link is read (50) */
  uint32_t start_timeout_ms;    /**< STARTING without the interface up (5000) */
  uint32_t join_timeout_ms;     /**< JOINING without an address (20000) */
  uint32_t recovery_timeout_ms; /**< RECOVERING without the link back (20000) */
  uint32_t backoff_base_ms;     /**< first retry delay (1000) */
  uint32_t backoff_max_ms;      /**< longest retry delay (30000) */
  uint8_t jitter_pct;           /**< the delay is drawn from nominal +/- this % (50) */
  uint8_t restart_after_failures; /**< restartable failures before a radio restart (5; 0 = never) */
  /** A join's longest wait while the port reads LEAVING (300; 0 = none): polled, no delay. */
  uint32_t leave_timeout_ms;
  uint8_t select;           /**< an owlink_select_t: how the next network is chosen (ORDER) */
  bool prefer_last;         /**< the network that last connected first in each round (false) */
  uint32_t scan_timeout_ms; /**< SCANNING's longest wait (10000; not 0 with a scan policy) */
  uint32_t health_period_ms;  /**< a health probe this often in CONNECTED (0: off, the default) */
  uint32_t health_timeout_ms; /**< a probe's longest wait (5000; below the period) */
  uint8_t health_failures;    /**< failed probes in a row before a NO_TRAFFIC rejoin (2) */
  uint8_t health_target[4];   /**< the address probed (0.0.0.0: the gateway, the default) */
  /** After a scan, join the chosen network's strongest access point by its BSSID (false). */
  bool scan_bssid;
  /** A network's cooldown after cooldown_failures failed joins in a row (0: off, the default);
   *  the choice skips it while another network is available. docs/api.md#cooldown */
  uint32_t cooldown_ms;
  uint8_t cooldown_failures; /**< failed joins in a row before a cooldown (3; 1 or more) */
  int16_t roam_rssi_dbm;     /**< weak-signal roaming: RSSI below this twice (0: off; negative) */
  uint32_t roam_check_ms;    /**< how often the RSSI is read for it (5000; not 0 with it on) */
  uint32_t roam_scan_ms;     /**< roaming's periodic trigger: a roam scan this often (0: off) */
  uint32_t roam_scan_min_ms; /**< the least time between two roam scans (60000) */
  uint8_t roam_margin_db;    /**< a candidate reads at least this much stronger (8) */
  uint8_t roam_scope;        /**< an owlink_roam_t: where roaming may move (SAME_SSID) */
  uint32_t inet_period_ms;   /**< an internet probe this often in CONNECTED (0: off, the default) */
  uint8_t inet_kind;         /**< an owlink_inet_t: a DNS query or an HTTP GET (DNS) */
  const char *inet_host;     /**< the name to resolve (DNS) or the server (HTTP); kept (NULL) */
  const char *inet_path;     /**< HTTP: the path to GET, from "/"; kept (NULL) */
  uint16_t inet_port;        /**< HTTP: the server's TCP port (80) */
  uint16_t inet_status;      /**< HTTP: the status that passes (204) */
  uint8_t inet_dns_server[4]; /**< the DNS server asked (0.0.0.0: the station's own, the default) */
  uint32_t inet_timeout_ms;  /**< a whole probe's longest wait (5000; below the period) */
  uint8_t inet_failures;     /**< failed probes in a row before the internet reads down (2) */
  bool inet_rejoin;          /**< at that limit, rejoin with NO_TRAFFIC instead (false) */
} owlink_config_t;

/** Counters since owlink_init(). */
typedef struct
{
  uint32_t join_attempts;
  uint32_t join_successes; /**< JOINING ended in CONNECTED */
  uint32_t failures;       /**< entries to BACKOFF */
  uint32_t disconnects;    /**< exits from CONNECTED */
  uint32_t radio_restarts;
  /** The polling task's lock takes and gives that failed (owlink_set_lock()'s hook returned
   *  false), early calls of owlink_poll() included; stored at its next successful take. */
  uint32_t lock_failures;
  uint32_t failures_by_reason[OWLINK_REASON_COUNT];
  bool has_connected;
  uint64_t last_connect_ms; /**< the manager's clock at the latest entry to CONNECTED */
  uint32_t probes;          /**< health probes sent (abandoned ones included) */
  uint32_t probe_failures;  /**< health probes that failed or timed out */
  uint32_t probes_skipped;  /**< health probes that couldn't be sent (no gateway, no buffer) */
  uint32_t cooldowns;       /**< cooldowns started (a network's failed joins in a row) */
  uint32_t events;          /**< events raised: the latest event's number (wraps at 2^32) */
  uint32_t roams;           /**< roams started (moves to a stronger access point) */
  uint32_t roam_scans;      /**< roam scans started */
  uint32_t inet_probes;     /**< internet probes started */
  uint32_t inet_failures;   /**< internet probes that failed or timed out */
  uint32_t inet_skipped;    /**< internet probes that couldn't start (no DNS server, no socket) */
} owlink_counters_t;

/** A consistent copy of the manager's status. Durations are 64-bit: the manager's clock runs
 *  past now_ms()'s 2^32 wrap (49.7 days). docs/api.md#owlink_status_t */
typedef struct
{
  owlink_state_t state;
  uint64_t time_in_state_ms;
  bool has_failure;
  owlink_reason_t last_reason; /**< the latest failure (entry to BACKOFF) */
  int32_t last_raw;
  uint64_t failure_age_ms;
  uint32_t next_retry_ms; /**< in BACKOFF: time to the next attempt, else 0 */
  owlink_counters_t counters;
  /** The network in use, or tried next (with a choosing policy, the latest tried until the
   *  next join chooses). A copy. */
  char ssid[OWLINK_SSID_MAX_LEN + 1U];
  uint8_t network;                      /**< its index in the list, from 0 */
  uint8_t network_count;                /**< networks in the list (1 or more); 0: not read */
  /** The latest failure's network (a copy), or "" when unknown (after a change of networks). */
  char failure_ssid[OWLINK_SSID_MAX_LEN + 1U];
  /** A change of networks recorded, not yet carried out; once false after the latest request,
   *  no earlier list, string or pin array is in use. docs/api.md#owlink_set_network */
  bool network_change_pending;
  /** In CONNECTED: the connection's number, which a traffic report names; 0 in every other
   *  state. docs/api.md#owlink_report_no_traffic */
  uint32_t connection;
  bool health_on;           /**< health probes are on (health_period_ms not 0) */
  bool cooldown_on;         /**< cooldowns are on (cooldown_ms not 0) */
  uint8_t networks_cooling; /**< networks in a cooldown now */
  uint16_t history_capacity; /**< the event history's entries (0: off) */
  uint16_t history_count;    /**< the events it keeps now */
  bool roam_on;              /**< roaming is on (roam_rssi_dbm or roam_scan_ms not 0) */
  bool inet_on;              /**< the internet probe is on (inet_period_ms not 0) */
  owlink_internet_t inet_state; /**< what it says in this connection (UNKNOWN outside CONNECTED) */
  /** The latest internet probe result's code (0 before any). docs/api.md#internet-probe */
  int32_t inet_code;
} owlink_status_t;

/** One network's failures and cooldown (owlink_get_network_state()). */
typedef struct
{
  uint8_t failures;          /**< failed joins in a row, since its latest reset or cooldown */
  bool cooling;              /**< in a cooldown now */
  uint32_t cooldown_left_ms; /**< the time to the cooldown's end, else 0 */
} owlink_network_state_t;

/** What happened: one event per transition, each implying the state it enters (INTERNET_UP and
 *  _DOWN, raised in CONNECTED, enter none); leaving CONNECTED also raises DISCONNECTED first. */
typedef enum
{
  OWLINK_EVENT_STARTED = 0,      /**< start() carried out: STARTING (interface wait) */
  OWLINK_EVENT_JOINING,          /**< a join attempt started: JOINING */
  OWLINK_EVENT_CONNECTED,        /**< joined with an address: CONNECTED */
  OWLINK_EVENT_LINK_INTERRUPTED, /**< the link or the address went; the driver recovers
                                      by itself: RECOVERING */
  OWLINK_EVENT_FAILED,           /**< a failure: BACKOFF until retry_ms has passed */
  OWLINK_EVENT_RADIO_RESTARTED,  /**< repeated failures restarted the radio: STARTING */
  OWLINK_EVENT_INTERFACE_OFF,    /**< the backoff ended with the interface off: STARTING */
  OWLINK_EVENT_STOPPED,          /**< stop() carried out: IDLE */
  OWLINK_EVENT_DISCONNECTED,     /**< left CONNECTED: raised just before the event of the
                                      transition that left it, with its reason and raw */
  OWLINK_EVENT_NETWORK_CHANGED,  /**< a change of networks carried out while running:
                                      STARTING, on the new list */
  OWLINK_EVENT_SCANNING,         /**< a scan started before choosing the network: SCANNING */
  OWLINK_EVENT_INTERNET_UP,      /**< the internet probe passed, the internet not known OK */
  OWLINK_EVENT_INTERNET_DOWN,    /**< inet_failures internet probes failed in a row */
  OWLINK_EVENT_COUNT
} owlink_event_id_t;

/** An event. The fields that don't apply to its id are NONE / 0. docs/api.md#owlink_event_t */
typedef struct
{
  owlink_event_id_t id;
  /** FAILED: the failure. LINK_INTERRUPTED: LINK_LOST or IP_LOST. JOINING: ROAMING for a roam.
   *  DISCONNECTED: the reason of the event after it (NONE before STOPPED). Else NONE. */
  owlink_reason_t reason;
  /** FAILED (and the DISCONNECTED before it): the platform's code; INTERNET_UP and _DOWN: the
   *  probe's code (docs/api.md#internet-probe); else 0. */
  int32_t raw;
  uint32_t retry_ms; /**< FAILED: time until the next attempt, else 0 */
  /** CONNECTED: its number for the traffic reports (new each entry); INTERNET_*: the current one */
  uint32_t connection;
  /** The network concerned, never NULL: STARTED and NETWORK_CHANGED the list's first, JOINING
   *  the one joined, others the one the transition began on. A copy, valid during the call. */
  const char *ssid;
  bool has_bssid;   /**< JOINING: the join targets an access point (bssid); else false */
  uint8_t bssid[6]; /**< that access point, else zero */
  uint32_t number;  /**< the event's running number, from 1 (counters.events; wraps at 2^32) */
} owlink_event_t;

/** Event callback: once per event, from owlink_poll() (its task, without the lock, after the
 *  transition's port call); @p event valid during the call. docs/api.md#owlink_event_cb_t */
typedef void (*owlink_event_cb_t)(void *user, const owlink_event_t *event);

/** One event as the history keeps it (owlink_get_history()). docs/api.md#owlink_history_entry_t */
typedef struct
{
  uint32_t number;  /**< the event's running number */
  uint64_t at_ms;   /**< the manager's clock when it happened */
  uint64_t age_ms;  /**< the time since, worked out by owlink_get_history() */
  owlink_event_id_t id;
  owlink_reason_t reason;
  int32_t raw;
  uint32_t retry_ms;
  uint32_t connection;
  char ssid[OWLINK_SSID_MAX_LEN + 1U]; /**< a copy of the event's SSID */
  bool has_bssid;   /**< JOINING: the join targets an access point (bssid) */
  uint8_t bssid[6];
} owlink_history_entry_t;

/** The networks whose failures and cooldown the manager tracks at once. */
#define OWLINK_COOLDOWN_SLOTS 8U

/* A tracked network's failures and cooldown (owlink_select.c); network 0xFF: a free slot. */
typedef struct
{
  uint8_t network;
  uint8_t failures;  /* failed joins in a row */
  bool cooling;      /* a cooldown until until_ms */
  bool unproven;     /* since a NO_TRAFFIC failure counted, until traffic proves it */
  bool restartable;  /* the latest counted failure is one a radio restart answers */
  uint64_t until_ms; /* on the manager's clock */
} owlink_cooldown_slot_t;

/** The manager. Caller-owned, so it can be static; its fields are private. */
typedef struct
{
  owlink_port_t port;
  owlink_config_t cfg;
  owlink_network_t single;          /* owlink_init()'s network */
  const owlink_network_t *networks; /* owlink_init_networks()'s list; NULL: single */
  const owlink_bssid_t *bssids;     /* the list's pins (owlink_init_networks_bssid()); NULL: none */
  uint8_t network_count;
  uint8_t network_index;            /* the network in use, or tried next / latest tried */
  bool has_failure_network;
  uint8_t failure_network;          /* the latest failure's network, in the current list */
  bool change_pending;              /* a change of networks requested, not yet carried out */
  owlink_network_t pending_single;  /* owlink_set_network()'s network */
  const owlink_network_t *pending_networks; /* owlink_set_networks()'s list; NULL: single */
  const owlink_bssid_t *pending_bssids;     /* its pins; NULL: none */
  uint8_t pending_count;
  owlink_event_cb_t event_cb;
  void *event_user;
  owlink_lock_fn_t lock_fn; /* owlink_set_lock(); NULL: no lock */
  void *lock_arg;
  bool initialised;
  bool run_requested;
  uint32_t tick_ms;  /* the latest now_ms() reading in clock_ms */
  uint64_t clock_ms; /* the manager's clock: ms since owlink_init() */
  owlink_state_t state;
  uint64_t state_ms; /* clock_ms at the entry to the state */
  bool polled;
  uint32_t poll_ms;  /* now_ms() at the latest poll that ran */
  uint32_t wait_ms;
  uint32_t backoff_ms;
  uint8_t backoff_n;
  uint8_t restartable_failures;
  bool has_failure;
  owlink_reason_t last_reason;
  int32_t last_raw;
  uint64_t failure_ms; /* clock_ms at the latest failure */
  owlink_counters_t counters;
  uint32_t connection;        /* the latest entry to CONNECTED's number (0: none yet) */
  uint8_t traffic_report;     /* the application's latest traffic report (owlink.c) */
  uint32_t traffic_report_on; /* the connection that report is about */
  bool traffic_unproven;      /* since a NO_TRAFFIC failure, until traffic is reported OK */
  bool wake_requested;        /* owlink_wake(): the next poll runs at once */
  /* The poller's own (no lock): a transition or notice whose commit failed, kept for its retry. */
  bool commit_pending;
  owlink_event_id_t pending_id;
  owlink_reason_t pending_reason;
  int32_t pending_raw;
  uint32_t pending_retry_ms;
  bool pending_then_driver_error; /* owlink_begin_join()'s owed leave() and FAILED */
  uint32_t lock_failures_unsaved; /* failed takes and gives, stored at the next good take */
  /* The poller's own: the choice of network (owlink_select.c) with a policy or prefer_last. */
  uint8_t tried[(OWLINK_NETWORKS_MAX + 7U) / 8U]; /* the networks tried in this round */
  uint8_t round_scan;     /* this round's scan: none yet, DONE (results count) or of no use */
  bool plain_retry;       /* the next join retries network_index (a failure after a connection) */
  uint8_t order_next;     /* ORDER's next network: where list order would move the index */
  bool has_last;          /* last_connected is set (forgotten on a change of networks) */
  uint8_t last_connected; /* the network that last connected */
  uint8_t join_index;     /* the network the latest join started on; JOINING's commit stores it */
  bool join_has_bssid;    /* that join targets an access point (a pin, or the scan's) */
  uint8_t join_bssid[6];
  uint8_t join_channel;   /* its channel hint (0: unknown) */
  /* The poller's own: the health probes in CONNECTED (owlink_health.c). */
  bool probing;              /* a probe in flight */
  uint64_t probe_ms;         /* the clock when it started */
  uint64_t health_since_ms;  /* the next probe is due health_period_ms after this */
  uint8_t probe_fail_count;  /* failed probes in a row */
  uint32_t probes_unsaved;   /* the counters' deltas, stored at the poller's next good take */
  uint32_t probe_failures_unsaved;
  uint32_t probes_skipped_unsaved;
  /* Written under the lock (owlink_select.c): the networks' failures and cooldowns. */
  owlink_cooldown_slot_t cooldown[OWLINK_COOLDOWN_SLOTS];
  bool cooldown_reset_unsaved;    /* traffic proven: that network reset at the next good take */
  uint8_t cooldown_reset_network;
  /* The application's event history (owlink_set_history()), written under the lock. */
  owlink_history_entry_t *history;
  uint16_t history_capacity;      /* its entries; 0: off */
  uint16_t history_count;         /* the events kept */
  uint16_t history_next;          /* the slot the next event goes to */
  /* The poller's own: roaming in CONNECTED (owlink_roam.c). */
  bool roam_scanning;            /* a roam scan runs */
  bool roam_asked;               /* a roam scan asked for, not yet started */
  uint8_t roam_weak;             /* weak RSSI reads in a row */
  uint64_t roam_scan_start_ms;   /* the clock when that scan started */
  uint64_t roam_check_due_ms;    /* the next RSSI read */
  uint64_t roam_periodic_due_ms; /* the next periodic roam scan */
  bool has_roam_retry;           /* a refused start is retried at roam_retry_ms */
  uint64_t roam_retry_ms;
  bool has_roam_scan;            /* a roam scan started since owlink_init() */
  uint64_t roam_last_scan_ms;    /* the clock at the latest one's start */
  uint8_t roam_avoid_bssid[6];   /* a failed roam's target, skipped by the next roam scans */
  uint8_t roam_avoid_scans;      /* roam scans left that skip it */
  uint32_t roam_scans_unsaved;   /* counters.roam_scans' delta, stored at the next good take */
  /* Set by the poller's commits (owlink.c): a roam's JOINING, and its owed join. */
  bool roam_join;                /* the JOINING in progress is a roam's */
  bool roam_join_owed;           /* its join_bssid() waits for the old association to go */
  uint8_t roam_from;             /* the network the roam left */
  uint64_t roam_join_ms;         /* the clock at its join_bssid() call */
  /* The poller's own: the internet probe in CONNECTED (owlink_inet.c). */
  bool inet_probing;             /* a probe in flight */
  uint64_t inet_probe_ms;        /* the clock when it started */
  uint64_t inet_due_ms;          /* the clock of the next start */
  uint8_t inet_fail_count;       /* failed probes in a row */
  uint8_t inet_wanted;           /* the owlink_internet_t the results call for (a notice) */
  uint32_t inet_probes_unsaved;  /* the counters' deltas, stored at the poller's next good take */
  uint32_t inet_failures_unsaved;
  uint32_t inet_skipped_unsaved;
  int32_t inet_code_unsaved;     /* the latest result's code, stored at the next good take */
  bool has_inet_code_unsaved;
  /* Written under the lock: what the internet probe says (a notice's commit), its latest code. */
  owlink_internet_t inet_state;
  int32_t inet_code;
} owlink_t;

/** Fill @p cfg with the documented defaults. docs/api.md#owlink_config_defaults */
owlink_result_t owlink_config_defaults(owlink_config_t *cfg);

/** Prepare @p m for one network (@p cfg NULL: the defaults), keeping @p ssid and @p password
 *  as pointers; *m is written only on OWLINK_OK. docs/api.md#owlink_init */
owlink_result_t owlink_init(owlink_t *m, const owlink_port_t *port,
                            const owlink_config_t *cfg, const char *ssid,
                            const char *password);

/** Prepare @p m with @p count networks to choose from, the list kept as a pointer; otherwise as
 *  owlink_init(). docs/api.md#owlink_init_networks */
owlink_result_t owlink_init_networks(owlink_t *m, const owlink_port_t *port,
                                     const owlink_config_t *cfg, const owlink_network_t *networks,
                                     size_t count);

/** As owlink_init_networks(), with @p bssids (NULL: none) pinning each network to an access
 *  point, kept as a pointer. docs/api.md#owlink_init_networks_bssid */
owlink_result_t owlink_init_networks_bssid(owlink_t *m, const owlink_port_t *port,
                                           const owlink_config_t *cfg,
                                           const owlink_network_t *networks,
                                           const owlink_bssid_t *bssids, size_t count);

/** Change the network: recorded, carried out by the next due owlink_poll(); the strings stay
 *  borrowed. Any task, a port call, the callback. docs/api.md#owlink_set_network */
owlink_result_t owlink_set_network(owlink_t *m, const char *ssid, const char *password);

/** Change the list of networks, as owlink_init_networks() gives it; otherwise as
 *  owlink_set_network(). docs/api.md#owlink_set_networks */
owlink_result_t owlink_set_networks(owlink_t *m, const owlink_network_t *networks, size_t count);

/** As owlink_set_networks(), with the list's pins (owlink_init_networks_bssid()).
 *  docs/api.md#owlink_set_networks_bssid */
owlink_result_t owlink_set_networks_bssid(owlink_t *m, const owlink_network_t *networks,
                                          const owlink_bssid_t *bssids, size_t count);

/** Set the event callback (NULL for none). docs/api.md#owlink_set_event_cb */
owlink_result_t owlink_set_event_cb(owlink_t *m, owlink_event_cb_t cb, void *user);

/** Keep the latest events in @p entries (@p count of them, kept as a pointer; 0: off), emptied
 *  now; the old buffer is free once it returns. docs/api.md#owlink_set_history */
owlink_result_t owlink_set_history(owlink_t *m, owlink_history_entry_t *entries, size_t count);

/** Guard @p m with the lock hook @p fn (NULL: none), after init and before other tasks use it;
 *  kept only if its trial take and give succeed. docs/api.md#owlink_set_lock */
owlink_result_t owlink_set_lock(owlink_t *m, owlink_lock_fn_t fn, void *arg);

/** Request running / stopped: recorded (the last call wins), carried out by the next due
 *  owlink_poll(). Any task, the callback. docs/api.md#owlink_start */
owlink_result_t owlink_start(owlink_t *m);
owlink_result_t owlink_stop(owlink_t *m);

/** Run the state machine; returns the ms until it next needs to run (never waits). A NULL or
 *  uninitialised @p m: OWLINK_DEFAULT_POLL_PERIOD_MS. docs/api.md#owlink_poll */
uint32_t owlink_poll(owlink_t *m);

/** The next owlink_poll() runs at once: for the task a port's wake hook woke. Any task, the
 *  callback; never an interrupt, never the hook itself. docs/api.md#owlink_wake */
owlink_result_t owlink_wake(owlink_t *m);

/** Copy the status, under the lock; *out is zeroed first. docs/api.md#owlink_get_status */
owlink_result_t owlink_get_status(const owlink_t *m, owlink_status_t *out);

/** Connection details from the port, without the lock; *out is zeroed first.
 *  docs/api.md#owlink_get_info */
owlink_result_t owlink_get_info(const owlink_t *m, owlink_info_t *out);

/** Result @p index of the port's latest (or current) scan into *out, zeroed first; without the
 *  lock. OWLINK_ERR_NO_ENTRY past the last. docs/api.md#owlink_get_scan_entry */
owlink_result_t owlink_get_scan_entry(const owlink_t *m, uint16_t index, owlink_scan_entry_t *out);

/** Copy network @p index's failures and cooldown, read under the lock; *out is zeroed first.
 *  OWLINK_ERR_NO_ENTRY past the list. docs/api.md#owlink_get_network_state */
owlink_result_t owlink_get_network_state(const owlink_t *m, size_t index,
                                         owlink_network_state_t *out);

/** Copy the oldest kept event numbered after @p after, read under the lock; *out is zeroed
 *  first. OWLINK_ERR_NO_ENTRY when none. docs/api.md#owlink_get_history */
owlink_result_t owlink_get_history(const owlink_t *m, uint32_t after, owlink_history_entry_t *out);

/** True in CONNECTED only; false also when it can't tell (owlink_get_status() says why).
 *  docs/api.md#owlink_is_connected */
bool owlink_is_connected(const owlink_t *m);

/** The application's check saw no traffic on @p connection: recorded for the next due
 *  owlink_poll() only while CONNECTED with it current. docs/api.md#owlink_report_no_traffic */
owlink_result_t owlink_report_no_traffic(owlink_t *m, uint32_t connection);

/** The check passed on @p connection: after a NO_TRAFFIC failure the escalation count starts
 *  over. As owlink_report_no_traffic(). docs/api.md#owlink_report_traffic_ok */
owlink_result_t owlink_report_traffic_ok(owlink_t *m, uint32_t connection);

/** Names for logs and the status lines ("?" for a value out of range). */
const char *owlink_state_name(owlink_state_t state);
const char *owlink_reason_name(owlink_reason_t reason);
const char *owlink_event_name(owlink_event_id_t id);

/** The configuration checks owlink_init() makes that need no port: OWLINK_ERR_CONFIG for a bad
 *  value. Any context. docs/api.md#owlink_config_check */
owlink_result_t owlink_config_check(const owlink_config_t *cfg);

/** The checks of a list that need no port (count, SSIDs, passwords, pins), each entry in turn.
 *  Any context. docs/api.md#owlink_networks_check */
owlink_result_t owlink_networks_check(const owlink_network_t *networks,
                                      const owlink_bssid_t *bssids, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_H */
