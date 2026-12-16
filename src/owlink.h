/**
 * @file wifi_conn_mgr.h
 * @brief Portable Wi-Fi connectivity manager: one state machine that owns the station's
 *        connection (joins, backoff with jitter, recovery and radio-restart escalation).
 *
 * The core is plain C99 with static memory and runs from a bare-metal superloop or an RTOS
 * task: the caller calls wifi_conn_mgr_poll() and waits the time it returns. A port
 * (wifi_conn_mgr_port_t) adapts it to a platform. README.md describes the states, the
 * transition table, the port contract and the locking rules; SCENARIOS.md the tested
 * behaviour.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef WIFI_CONN_MGR_H
#define WIFI_CONN_MGR_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Manager states. */
typedef enum
{
  WIFI_CONN_MGR_STATE_IDLE = 0,   /**< not started */
  WIFI_CONN_MGR_STATE_STARTING,   /**< waiting for the interface to come up */
  WIFI_CONN_MGR_STATE_JOINING,    /**< association, authentication and DHCP */
  WIFI_CONN_MGR_STATE_CONNECTED,  /**< joined with an address */
  WIFI_CONN_MGR_STATE_RECOVERING, /**< link interrupted: the driver rejoins or renews by itself */
  WIFI_CONN_MGR_STATE_BACKOFF,    /**< waiting before the next attempt */
  WIFI_CONN_MGR_STATE_COUNT
} wifi_conn_mgr_state_t;

/** Why the manager left a state; kept apart from the state itself. */
typedef enum
{
  WIFI_CONN_MGR_REASON_NONE = 0,
  WIFI_CONN_MGR_REASON_AUTH_FAILED,      /**< wrong password, or a weak signal */
  WIFI_CONN_MGR_REASON_AP_NOT_FOUND,     /**< no access point with the SSID */
  WIFI_CONN_MGR_REASON_ASSOC_FAILED,     /**< the access point refused the association */
  WIFI_CONN_MGR_REASON_CONNECT_FAILED,   /**< a join failure the platform can't classify */
  WIFI_CONN_MGR_REASON_DHCP_TIMEOUT,     /**< associated, but no address in time */
  WIFI_CONN_MGR_REASON_JOIN_TIMEOUT,     /**< no association in time */
  WIFI_CONN_MGR_REASON_LINK_LOST,        /**< an established link dropped */
  WIFI_CONN_MGR_REASON_IP_LOST,          /**< the address went while the link stayed */
  WIFI_CONN_MGR_REASON_RECOVERY_TIMEOUT, /**< the driver's own recovery did not finish */
  WIFI_CONN_MGR_REASON_DRIVER_ERROR,     /**< the driver refused a call or the interface went off */
  WIFI_CONN_MGR_REASON_COUNT
} wifi_conn_mgr_reason_t;

/** The station's link, as a port reports it. */
typedef enum
{
  WIFI_CONN_MGR_LINK_OFF = 0, /**< interface not up */
  WIFI_CONN_MGR_LINK_DOWN,    /**< up, not joined, no failure reported */
  WIFI_CONN_MGR_LINK_JOINING, /**< joining (also the driver's own rejoin) */
  WIFI_CONN_MGR_LINK_NO_IP,   /**< associated, no address */
  WIFI_CONN_MGR_LINK_UP,      /**< associated with an address */
  WIFI_CONN_MGR_LINK_FAILED   /**< the attempt failed: see reason and raw */
} wifi_conn_mgr_link_t;

/** A port's link reading. */
typedef struct
{
  wifi_conn_mgr_link_t link;
  /** With WIFI_CONN_MGR_LINK_FAILED, the failure. With JOINING, a failure the platform
   *  still shows from before (MicroPython ESP32), taken as the attempt's result if the join
   *  times out. Else NONE. */
  wifi_conn_mgr_reason_t reason;
  int32_t raw;                   /**< the platform's own code, shown in the status lines */
} wifi_conn_mgr_link_status_t;

/** Connection details for display. */
typedef struct
{
  bool has_ip;
  uint8_t ip[4]; /**< in network order: ip[0] is the first number */
  bool has_rssi;
  int16_t rssi_dbm;
  bool has_channel;
  uint8_t channel;
} wifi_conn_mgr_info_t;

/**
 * Platform port: function pointers plus a context, passed back as the first argument.
 * The manager never holds its lock while it calls any of them.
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
  void (*link_status)(void *ctx, wifi_conn_mgr_link_status_t *out);
  /** Power-cycle the radio (or the closest the platform offers) and bring the station
   *  interface up again. */
  void (*radio_restart)(void *ctx);
  /** Milliseconds; wraps only at 2^32. */
  uint32_t (*now_ms)(void *ctx);
  /** 32 random bits, for the backoff jitter. */
  uint32_t (*rand32)(void *ctx);
  /** Guard the manager's own fields; both NULL on bare metal. Never nested. */
  void (*lock)(void *ctx);
  void (*unlock)(void *ctx);
  /** Connection details; callable from any task. */
  void (*info)(void *ctx, wifi_conn_mgr_info_t *out);
} wifi_conn_mgr_port_t;

/** Configuration; wifi_conn_mgr_config_defaults() gives the documented defaults. */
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
} wifi_conn_mgr_config_t;

/** Counters since wifi_conn_mgr_init(). */
typedef struct
{
  uint32_t join_attempts;
  uint32_t join_successes; /**< JOINING ended in CONNECTED */
  uint32_t failures;       /**< entries to BACKOFF */
  uint32_t disconnects;    /**< exits from CONNECTED */
  uint32_t radio_restarts;
  uint32_t failures_by_reason[WIFI_CONN_MGR_REASON_COUNT];
  bool has_connected;
  uint64_t last_connect_ms; /**< the manager's clock at the latest entry to CONNECTED */
} wifi_conn_mgr_counters_t;

/** A consistent copy of the manager's status. Durations are 64-bit: the manager's clock
 *  extends now_ms() past its 2^32 wrap (49.7 days). */
typedef struct
{
  wifi_conn_mgr_state_t state;
  uint64_t time_in_state_ms;
  bool has_failure;
  wifi_conn_mgr_reason_t last_reason; /**< the latest failure (entry to BACKOFF) */
  int32_t last_raw;
  uint64_t failure_age_ms;
  uint32_t next_retry_ms; /**< in BACKOFF: time to the next attempt, else 0 */
  wifi_conn_mgr_counters_t counters;
  const char *ssid;
} wifi_conn_mgr_status_t;

/** What happened: one event per transition, each implying the state it enters; leaving
 *  CONNECTED also raises DISCONNECTED first. */
typedef enum
{
  WIFI_CONN_MGR_EVENT_STARTED = 0,      /**< start() carried out: STARTING (interface wait) */
  WIFI_CONN_MGR_EVENT_JOINING,          /**< a join attempt started: JOINING */
  WIFI_CONN_MGR_EVENT_CONNECTED,        /**< joined with an address: CONNECTED */
  WIFI_CONN_MGR_EVENT_LINK_INTERRUPTED, /**< the link or the address went; the driver recovers
                                             by itself: RECOVERING */
  WIFI_CONN_MGR_EVENT_FAILED,           /**< a failure: BACKOFF until retry_ms has passed */
  WIFI_CONN_MGR_EVENT_RADIO_RESTARTED,  /**< repeated failures restarted the radio: STARTING */
  WIFI_CONN_MGR_EVENT_INTERFACE_OFF,    /**< the backoff ended with the interface off: STARTING */
  WIFI_CONN_MGR_EVENT_STOPPED,          /**< stop() carried out: IDLE */
  WIFI_CONN_MGR_EVENT_DISCONNECTED,     /**< left CONNECTED: raised just before the event of the
                                             transition that left it, with its reason and raw */
  WIFI_CONN_MGR_EVENT_COUNT
} wifi_conn_mgr_event_id_t;

/** An event. The fields that don't apply to its id are NONE / 0. */
typedef struct
{
  wifi_conn_mgr_event_id_t id;
  /** FAILED: the failure. LINK_INTERRUPTED: LINK_LOST (the driver rejoins) or IP_LOST (DHCP
   *  renews). DISCONNECTED: the reason of the event that follows (NONE before STOPPED).
   *  Else NONE. */
  wifi_conn_mgr_reason_t reason;
  int32_t raw;       /**< FAILED (and the DISCONNECTED before it): the platform's code, else 0 */
  uint32_t retry_ms; /**< FAILED: time until the next attempt, else 0 */
} wifi_conn_mgr_event_t;

/**
 * Event callback: once per event, from inside wifi_conn_mgr_poll(), with the lock
 * released and after the port call the transition makes (so on RADIO_RESTARTED the radio
 * has already been restarted). It runs in the task that calls wifi_conn_mgr_poll().
 * @p event is valid only during the call.
 */
typedef void (*wifi_conn_mgr_event_cb_t)(void *user, const wifi_conn_mgr_event_t *event);

/** The manager. Caller-owned, so it can be static; its fields are private. */
typedef struct
{
  wifi_conn_mgr_port_t port;
  wifi_conn_mgr_config_t cfg;
  const char *ssid;
  const char *password;
  wifi_conn_mgr_event_cb_t event_cb;
  void *event_user;
  bool initialised;
  bool run_requested;
  uint32_t tick_ms;  /* the latest now_ms() reading in clock_ms */
  uint64_t clock_ms; /* the manager's clock: ms since wifi_conn_mgr_init() */
  wifi_conn_mgr_state_t state;
  uint64_t state_ms; /* clock_ms at the entry to the state */
  bool polled;
  uint32_t poll_ms;  /* now_ms() at the latest poll that ran */
  uint32_t wait_ms;
  uint32_t backoff_ms;
  uint8_t backoff_n;
  uint8_t restartable_failures;
  bool has_failure;
  wifi_conn_mgr_reason_t last_reason;
  int32_t last_raw;
  uint64_t failure_ms; /* clock_ms at the latest failure */
  wifi_conn_mgr_counters_t counters;
} wifi_conn_mgr_t;

/** Fill @p cfg with the documented defaults. */
void wifi_conn_mgr_config_defaults(wifi_conn_mgr_config_t *cfg);

/**
 * Prepare @p m. @p cfg NULL gives the defaults. @p ssid and @p password are kept as
 * pointers (static strings: nothing is copied); @p password may be NULL. Returns false for
 * a NULL manager, port or SSID, a port without a required function, a lock without an
 * unlock, or an invalid configuration (a zero period, timeout or backoff base, a base above
 * the maximum, or a jitter above 100 %).
 */
bool wifi_conn_mgr_init(wifi_conn_mgr_t *m, const wifi_conn_mgr_port_t *port,
                        const wifi_conn_mgr_config_t *cfg, const char *ssid,
                        const char *password);

/** Set the event callback (NULL for none). */
void wifi_conn_mgr_set_event_cb(wifi_conn_mgr_t *m, wifi_conn_mgr_event_cb_t cb, void *user);

/** Request running / stopped. Only recorded (the last call wins); the next due
 *  wifi_conn_mgr_poll() carries it out. Safe from any task and from the callback. */
void wifi_conn_mgr_start(wifi_conn_mgr_t *m);
void wifi_conn_mgr_stop(wifi_conn_mgr_t *m);

/**
 * Run the state machine. Returns the milliseconds until it next needs to run: at most
 * poll_period_ms, less when a timer expires sooner. A call before that time only reads
 * now_ms() and returns the remaining time, so a superloop can call it on every pass.
 */
uint32_t wifi_conn_mgr_poll(wifi_conn_mgr_t *m);

/** Copy the status (under the lock). */
void wifi_conn_mgr_get_status(const wifi_conn_mgr_t *m, wifi_conn_mgr_status_t *out);

/** Connection details from the port (without the lock). */
void wifi_conn_mgr_get_info(const wifi_conn_mgr_t *m, wifi_conn_mgr_info_t *out);

/** True in CONNECTED only. */
bool wifi_conn_mgr_is_connected(const wifi_conn_mgr_t *m);

/** Names for logs and the status lines ("?" for a value out of range). */
const char *wifi_conn_mgr_state_name(wifi_conn_mgr_state_t state);
const char *wifi_conn_mgr_reason_name(wifi_conn_mgr_reason_t reason);
const char *wifi_conn_mgr_event_name(wifi_conn_mgr_event_id_t id);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_CONN_MGR_H */
