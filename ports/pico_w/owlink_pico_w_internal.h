/**
 * @file owlink_pico_w_internal.h
 * @brief Internal to the Pico SDK port: what its setup (owlink_pico_w.c), link
 *        (owlink_pico_w_radio.c) and scan (owlink_pico_w_scan.c) files share.
 *
 * All of it is read and changed under cyw43_arch_lwip_begin() (recursive): info() and
 * owlink_get_scan_entry() may run in any task under an RTOS.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLINK_PICO_W_INTERNAL_H
#define OWLINK_PICO_W_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include "owlink_map.h"
#include "owlink.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The join tracker (owlink_map.h), armed by join(). */
extern owlink_cyw43_join_t owlink_pico_w_tracker;

/* owlink_pico_w_radio.c: the port's link functions. */
bool owlink_pico_w_join(void *ctx, const char *ssid, const char *password);
bool owlink_pico_w_join_bssid(void *ctx, const char *ssid, const char *password,
                              const uint8_t bssid[6], uint8_t channel);
void owlink_pico_w_leave(void *ctx);
void owlink_pico_w_link_status(void *ctx, owlink_link_status_t *out);
void owlink_pico_w_radio_restart(void *ctx);
void owlink_pico_w_info(void *ctx, owlink_info_t *out);

/* owlink_pico_w_scan.c: the scan functions. */
bool owlink_pico_w_scan_start(void *ctx);
owlink_scan_poll_t owlink_pico_w_scan_poll(void *ctx);
bool owlink_pico_w_scan_entry(void *ctx, uint16_t index, owlink_scan_entry_t *out);
/** Under cyw43_arch_lwip_begin(): a scan still running is abandoned (its results dropped). */
void owlink_pico_w_scan_abandon_locked(void);
/** Under cyw43_arch_lwip_begin(): no scan of the port's may be running (the radio on the
 *  station's channel). */
bool owlink_pico_w_scan_quiet_locked(uint32_t now_ms);

/* owlink_pico_w.c, under cyw43_arch_lwip_begin(): the internet probe abandoned (leave()), and
 * its deadline applied (link_status()); nothing without the probe modules. */
void owlink_pico_w_inet_abandon_locked(void);
void owlink_pico_w_inet_check_locked(void);

#ifdef __cplusplus
}
#endif

#endif /* OWLINK_PICO_W_INTERNAL_H */
