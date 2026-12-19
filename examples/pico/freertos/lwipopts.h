#ifndef _LWIPOPTS_H
#define _LWIPOPTS_H

// lwIP options for this example: the common settings of the Pico SDK's pico_w examples
// (raspberrypi/pico-examples), in lwipopts_examples_common.h, with lwIP in its own thread
// under FreeRTOS (NO_SYS 0, pico_cyw43_arch_lwip_sys_freertos).
#define NO_SYS 0
#include "lwipopts_examples_common.h"

// OpenWiFiLink's Pico W port wakes the polling task on the station's link and address
// changes (owlink_pico_w_notify_task()): it needs lwIP's netif callback.
#define LWIP_NETIF_EXT_STATUS_CALLBACK 1

// lwIP's threads and mailboxes, as pico-examples' FreeRTOS examples set them.
#define TCPIP_THREAD_STACKSIZE 1024
#define DEFAULT_THREAD_STACKSIZE 2048
#define DEFAULT_RAW_RECVMBOX_SIZE 8
#define TCPIP_MBOX_SIZE 8
#define LWIP_TIMEVAL_PRIVATE 0
#define LWIP_TCPIP_CORE_LOCKING_INPUT 1

#endif
