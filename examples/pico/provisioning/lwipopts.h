#ifndef _LWIPOPTS_H
#define _LWIPOPTS_H

// lwIP options for the provisioning example: the setup page's 3 connections, those still
// closing and the listener beside the probes' TCP; DNS, DHCP and the probes' UDP. The rest are
// the common settings of the Pico SDK's pico_w examples (examples/pico/basic).
#define MEMP_NUM_TCP_PCB 10
#define MEMP_NUM_UDP_PCB 8
// The heap holds each response until the phone acknowledges it, a full segment (TCP_MSS) each:
// 4000 bytes held two, and a page then waited while a join delayed the phone's ACKs.
#define MEM_SIZE 16384

#include "lwipopts_examples_common.h"

#endif
