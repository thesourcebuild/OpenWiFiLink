/**
 * @file owlink.h
 * @brief Portable Wi-Fi connectivity manager: one state machine that owns the station's
 *        connection (joins, backoff with jitter, recovery and radio-restart escalation),
 *        with a list of networks, network changes at runtime and the application's
 *        traffic check.
 *
 * The core is plain C99 with static memory and runs from a bare-metal superloop or an RTOS
 * task: the caller calls owlink_poll() and waits the time it returns. A port
 * (owlink_port_t) adapts it to a Wi-Fi driver; it knows no RTOS. Under an RTOS the
 * application guards the manager with owlink_set_lock(), and a port that sees Wi-Fi events
 * can wake the polling task through a wake hook (owlink_wake_fn_t). OpenRTOSAL (the
 * submodule lib/OpenRTOSAL) has both for FreeRTOS, CMSIS-RTOS2, ThreadX, Zephyr, pthread and
 * Win32, with the same shapes (rtosal_<rtos>_lock, rtosal_<rtos>_wake). README.md describes the
 * states, the transition table, the port contract and the locking rules; SCENARIOS.md the
 * tested behaviour.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_H
#define OWLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The longest SSID, in bytes (IEEE 802.11): owlink_init() rejects a longer one. */
#define OWLINK_SSID_MAX_LEN 32U

/** The longest password, in bytes (a WPA2 key as 64 hex digits): owlink_init() rejects a
 *  longer one. */
#define OWLINK_PASSWORD_MAX_LEN 64U

/** The most networks a list can hold: owlink_init_networks() and owlink_set_networks()
 *  reject more. */
#define OWLINK_NETWORKS_MAX 255U

/** Manager states. */
typedef enum
{
  OWLINK_STATE_IDLE = 0,   /**< not started */
  OWLINK_STATE_STARTING,   /**< waiting for the interface to come up */
  OWLINK_STATE_JOINING,    /**< association, authentication and DHCP */
  OWLINK_STATE_CONNECTED,  /**< joined with an address */
  OWLINK_STATE_RECOVERING, /**< link interrupted: the driver rejoins or renews by itself */
  OWLINK_STATE_BACKOFF,    /**< waiting before the next attempt */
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
  /** The port's leave() of an association hasn't finished: the driver hasn't yet handled
   *  the disassociation, whose late event would end a join started now. The manager holds
   *  the next join, without blocking, until the reading changes or leave_timeout_ms has
   *  passed; the port's next join() ends it. Read as DOWN anywhere else. */
  OWLINK_LINK_LEAVING
} owlink_link_t;

/** A port's link reading. */
typedef struct
{
  owlink_link_t link;
  /** With OWLINK_LINK_FAILED, the failure. With JOINING, a failure the platform
   *  still shows from before (MicroPython ESP32), taken as the attempt's result if the join
   *  times out. Else NONE. */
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

/** Connection details for display. */
typedef struct
{
  bool has_ip;
  uint8_t ip[4]; /**< in network order: ip[0] is the first number */
  bool has_rssi;
  int16_t rssi_dbm;
  bool has_channel;
  uint8_t channel;
} owlink_info_t;

/**
 * The lock hook (owlink_set_lock()): @p lock true takes the lock, waiting as long as it
 * takes; false gives it back. True when done, false when it failed. The manager never nests
 * it and never holds it across a port call or the event callback, so a plain (non-recursive)
 * mutex is enough. Not from an interrupt. @p arg is the one given to owlink_set_lock(), first
 * as in every hook here. The shape of OpenRTOSAL's rtosal_lock_fn_t, so its adapters
 * (rtosal_freertos_lock, ...) pass in directly.
 */
typedef bool (*owlink_lock_fn_t)(void *arg, bool lock);

/**
 * A wake hook, for the ports that see Wi-Fi events (owlink_pico_w_set_wake(),
 * owlink_esp_idf_set_wake()). The port calls it in its event context: it must return
 * quickly, never block and never take the manager's lock, so it is not owlink_wake()
 * itself (which takes it). It signals the task that polls; that task then calls
 * owlink_wake() and owlink_poll(). @p arg is the one given with it. The shape of OpenRTOSAL's
 * rtosal_wake_fn_t (rtosal_freertos_wake, ...).
 */
typedef void (*owlink_wake_fn_t)(void *arg);

/**
 * Platform port: function pointers plus a context, passed back as the first argument.
 * The manager never holds its lock while it calls any of them. A port knows no RTOS: the
 * lock is the application's (owlink_set_lock()).
 */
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
} owlink_port_t;

/** Configuration; owlink_config_defaults() gives the documented defaults. */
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
  /** How long a join waits, at most, while the port reports LEAVING (300; 0 = no wait).
   *  The wait is a state the manager polls, never a delay. */
  uint32_t leave_timeout_ms;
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
} owlink_counters_t;

/** A consistent copy of the manager's status. Durations are 64-bit: the manager's clock
 *  extends now_ms() past its 2^32 wrap (49.7 days). */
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
  char ssid[OWLINK_SSID_MAX_LEN + 1U]; /**< the network in use or tried next (a copy) */
  uint8_t network;                      /**< its index in the list, from 0 */
  /** How many networks the list has (1 or more). 0: the status could not be read (the lock
   *  failed): every field is 0. */
  uint8_t network_count;
  /** The network of the latest failure (a copy), or "" when unknown (after a change of
   *  networks). */
  char failure_ssid[OWLINK_SSID_MAX_LEN + 1U];
  /** A change of networks is recorded and not yet carried out. Once it reads false after the
   *  latest owlink_set_network() / owlink_set_networks(), the manager uses no earlier list
   *  or string any more. */
  bool network_change_pending;
  /** In CONNECTED: the connection's number, which a traffic report names (see
   *  owlink_report_no_traffic()); 0 in every other state. */
  uint32_t connection;
} owlink_status_t;

/** What happened: one event per transition, each implying the state it enters; leaving
 *  CONNECTED also raises DISCONNECTED first. */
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
  OWLINK_EVENT_NETWORK_CHANGED,  /**< owlink_set_network() / owlink_set_networks() carried
                                      out while running: STARTING, joining the new first
                                      network */
  OWLINK_EVENT_COUNT
} owlink_event_id_t;

/** An event. The fields that don't apply to its id are NONE / 0. */
typedef struct
{
  owlink_event_id_t id;
  /** FAILED: the failure. LINK_INTERRUPTED: LINK_LOST (the driver rejoins) or IP_LOST (DHCP
   *  renews). DISCONNECTED: the reason of the event that follows (NONE before STOPPED).
   *  Else NONE. */
  owlink_reason_t reason;
  int32_t raw;       /**< FAILED (and the DISCONNECTED before it): the platform's code, else 0 */
  uint32_t retry_ms; /**< FAILED: time until the next attempt, else 0 */
  /** CONNECTED: the connection's number, for owlink_report_no_traffic() and
   *  owlink_report_traffic_ok(); else 0. Every entry to CONNECTED gets a new one. */
  uint32_t connection;
  /** The network the event concerns, never NULL: STARTED and NETWORK_CHANGED the network it
   *  joins first; every other event the network the manager was on when the transition began
   *  (FAILED the one that failed, STOPPED and a DISCONNECTED the one it left). A copy, valid
   *  only during the callback. */
  const char *ssid;
} owlink_event_t;

/**
 * Event callback: once per event, from inside owlink_poll(), with the lock
 * released and after the port call the transition makes (so on RADIO_RESTARTED the radio
 * has already been restarted). It runs in the task that calls owlink_poll().
 * @p event is valid only during the call.
 */
typedef void (*owlink_event_cb_t)(void *user, const owlink_event_t *event);

/** The manager. Caller-owned, so it can be static; its fields are private. */
typedef struct
{
  owlink_port_t port;
  owlink_config_t cfg;
  owlink_network_t single;          /* owlink_init()'s network */
  const owlink_network_t *networks; /* owlink_init_networks()'s list; NULL: single */
  uint8_t network_count;
  uint8_t network_index;            /* the network in use or tried next */
  bool has_failure_network;
  uint8_t failure_network;          /* the latest failure's network, in the current list */
  bool change_pending;              /* a change of networks requested, not yet carried out */
  owlink_network_t pending_single;  /* owlink_set_network()'s network */
  const owlink_network_t *pending_networks; /* owlink_set_networks()'s list; NULL: single */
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
  /* The poller's own (no lock): a transition whose commit failed (the lock), kept for the
   * next due poll's retry, and owlink_begin_join()'s owed leave() and FAILED. */
  bool commit_pending;
  owlink_event_id_t pending_id;
  owlink_reason_t pending_reason;
  int32_t pending_raw;
  uint32_t pending_retry_ms;
  bool pending_then_driver_error;
  uint32_t lock_failures_unsaved; /* failed takes and gives, stored at the next good take */
} owlink_t;

/** Fill @p cfg with the documented defaults. */
void owlink_config_defaults(owlink_config_t *cfg);

/**
 * Prepare @p m. @p cfg NULL gives the defaults. @p ssid and @p password are kept as
 * pointers (static strings: nothing is copied). @p password NULL is an open network, the
 * spelling every port understands; an empty string is passed to the driver as it is (the
 * Pico SDK, for one, then joins with WPA2 and an empty key, which fails). Returns false for
 * a NULL manager, port or SSID, an SSID of 0 or more than OWLINK_SSID_MAX_LEN bytes, a
 * password of more than OWLINK_PASSWORD_MAX_LEN bytes, a port without a required function,
 * or an invalid configuration (a zero period, timeout or backoff base, a base above the
 * maximum, or a jitter above 100 %). It clears the whole manager, a lock set before
 * included.
 */
bool owlink_init(owlink_t *m, const owlink_port_t *port,
                 const owlink_config_t *cfg, const char *ssid,
                 const char *password);

/**
 * Prepare @p m with @p count networks to choose from, as owlink_init() does with one. The
 * list is kept as a pointer (static: nothing is copied), and it, its entries and their
 * strings must stay as they are while the manager uses them. It starts with networks[0].
 * A join that fails, and a NO_TRAFFIC failure, move to the next network (round robin);
 * another failure after a connection retries the same network first; stop() returns to
 * networks[0]. Returns false for a NULL list, a count of 0 or above OWLINK_NETWORKS_MAX, an
 * entry owlink_init() would reject, or what owlink_init() rejects. A running manager must not
 * be copied.
 */
bool owlink_init_networks(owlink_t *m, const owlink_port_t *port,
                          const owlink_config_t *cfg, const owlink_network_t *networks,
                          size_t count);

/**
 * Change the network, as owlink_init() gives it: recorded, and carried out by the next due
 * owlink_poll() whose requests branch takes it: STOPPED, STARTED or NETWORK_CHANGED, in that
 * transition's commit, with the latest request at that moment (also one made during that
 * branch's leave()), or in IDLE without a start. A request made from any other port call
 * (join(), link_status()) or from a callback waits for the next due poll. The last request
 * wins. Running: leave(), DISCONNECTED (NONE) when it was connected, then NETWORK_CHANGED and
 * STARTING, joining the new network; the backoff and the escalation start over and the
 * counters stay. A pending stop() is carried out first (STOPPED), and a pending start() from
 * IDLE second (STARTED, on the new network); in IDLE without a start the change is made
 * with no event. The strings are kept as pointers. Storage that the current or a pending
 * configuration still references stays borrowed: it must stay as it is. Once
 * owlink_get_status() shows network_change_pending false after the latest request, the
 * manager references only that request's storage; storage that request doesn't share may
 * be reused. With several writers, the application coordinates which request's storage is
 * still in use. Returns false for an invalid network (as owlink_init() checks), and then
 * records nothing: an earlier pending request stays. Safe from any task, from a port call
 * and from the callback.
 */
bool owlink_set_network(owlink_t *m, const char *ssid, const char *password);

/** Change the list of networks, as owlink_init_networks() gives it; otherwise as
 *  owlink_set_network(). */
bool owlink_set_networks(owlink_t *m, const owlink_network_t *networks, size_t count);

/** Set the event callback (NULL for none). */
void owlink_set_event_cb(owlink_t *m, owlink_event_cb_t cb, void *user);

/**
 * Guard the manager with @p fn (NULL: no lock, as on bare metal), passing it @p arg. Every
 * function that other tasks may call takes it, and so does owlink_poll() around the
 * manager's own fields. OpenRTOSAL's adapters fit: owlink_set_lock(&wifi,
 * rtosal_freertos_lock, mutex). Call it after owlink_init() / owlink_init_networks() (which
 * clear it) and before any other task uses the manager, from a task with the kernel running:
 * it tries the hook once (a take, then a give) and keeps it only when both succeed. Returns
 * false for a NULL or uninitialised manager, or a hook that failed its trial (the manager then
 * keeps the lock it had; none after init).
 *
 * When a take fails later, the call changes nothing: owlink_set_network(s) and the traffic
 * reports return false; owlink_set_event_cb(), owlink_start(), owlink_stop() and
 * owlink_wake() do nothing; owlink_get_status() gives a zeroed status (network_count 0);
 * owlink_is_connected() false. owlink_poll() skips what it couldn't do under the lock, keeps a
 * transition whose commit failed and retries only that commit at the next due poll (no
 * repeated join(), leave() or radio_restart()), and counts its failures in
 * counters.lock_failures.
 */
bool owlink_set_lock(owlink_t *m, owlink_lock_fn_t fn, void *arg);

/** Request running / stopped. Only recorded (the last call wins); the next due
 *  owlink_poll() carries it out. Safe from any task and from the callback. */
void owlink_start(owlink_t *m);
void owlink_stop(owlink_t *m);

/**
 * Run the state machine. Returns the milliseconds until it next needs to run: at most
 * poll_period_ms, less when a timer expires sooner. A call before that time only reads
 * now_ms() and returns the remaining time, so a superloop can call it on every pass; after
 * owlink_wake() the next call runs at once. Never waits.
 */
uint32_t owlink_poll(owlink_t *m);

/**
 * Something changed (the port saw a Wi-Fi or address event): the next owlink_poll() runs
 * the state machine at once instead of returning the remaining wait. For an RTOS task that
 * sleeps until the time owlink_poll() returns and is woken early by the port's wake hook
 * (owlink_pico_w_set_wake(), owlink_esp_idf_set_wake()); the task calls it once woken. Only
 * recorded, under the lock; safe from any task and from the callback, not from an
 * interrupt, and never as the wake hook itself.
 */
void owlink_wake(owlink_t *m);

/** Copy the status (under the lock). */
void owlink_get_status(const owlink_t *m, owlink_status_t *out);

/** Connection details from the port (without the lock). */
void owlink_get_info(const owlink_t *m, owlink_info_t *out);

/** True in CONNECTED only. */
bool owlink_is_connected(const owlink_t *m);

/**
 * The application's own check (a probe of the gateway or a LAN host) saw no traffic on
 * connection @p connection: the CONNECTED event's number, or owlink_status_t.connection
 * taken when the probe started (0 outside CONNECTED). Recorded only while CONNECTED with that
 * connection current; true means recorded (queued for the next due owlink_poll()), not
 * carried out yet. A probe that spanned a reconnect, even to the same network, changes
 * nothing (false): probe again with the new number. Every entry to CONNECTED gets a new
 * number; stop() and changes of networks don't restart the count, so an old number never
 * comes back (until it wraps after 2^32 connections). The next due owlink_poll() carries it
 * out: leave(), DISCONNECTED and FAILED with OWLINK_REASON_NO_TRAFFIC, then the backoff and a
 * rejoin. NO_TRAFFIC counts towards a radio restart, and a connection made after it doesn't
 * reset that count until owlink_report_traffic_ok(). The last report wins. Safe from any task,
 * from a port call and from the callback; on bare metal, call it from the superloop, not an
 * interrupt.
 */
bool owlink_report_no_traffic(owlink_t *m, uint32_t connection);

/**
 * The application's check passed on connection @p connection: after a NO_TRAFFIC failure,
 * the escalation count starts over, as connecting normally does. Report it whenever a probe
 * passes after a failed one. Same rules as owlink_report_no_traffic(); the next due
 * owlink_poll() applies it right after it reads the link (a report made during that read
 * counts), whatever the reading.
 */
bool owlink_report_traffic_ok(owlink_t *m, uint32_t connection);

/** Names for logs and the status lines ("?" for a value out of range). */
const char *owlink_state_name(owlink_state_t state);
const char *owlink_reason_name(owlink_reason_t reason);
const char *owlink_event_name(owlink_event_id_t id);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_H */
