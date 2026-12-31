/*
 * test_owlink_ring.c: the ring under two threads (V11): one writer and one reader at once,
 * every byte arriving once and in order. Win32 threads on Windows, else pthreads; run under
 * ASan and TSan in the WSL gate. C only.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "extensions/provisioning/serial/owlink_ring.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

#define RING_SIZE 64U
#define TOTAL_BYTES 200000UL /* sent through the ring */

static owlink_ring_t s_ring;
static uint8_t s_storage[RING_SIZE];
static unsigned long s_bad;      /* bytes out of order (the reader's) */
static unsigned long s_received; /* the reader's count */
static unsigned long s_refused;  /* puts that didn't fit (the writer's) */

static void yield_cpu(void)
{
#if defined(_WIN32)
  (void)SwitchToThread();
#else
  (void)sched_yield();
#endif
}

/* Packets of 1 to 37 bytes, each byte the running count's low byte. */
static void writer(void)
{
  unsigned long sent = 0UL;
  uint8_t packet[40];
  size_t len = 1U;

  while (sent < TOTAL_BYTES)
  {
    size_t i;

    if (len > (size_t)(TOTAL_BYTES - sent))
    {
      len = (size_t)(TOTAL_BYTES - sent);
    }
    for (i = 0U; i < len; i++)
    {
      packet[i] = (uint8_t)(sent + i);
    }
    if (owlink_ring_put(&s_ring, packet, len))
    {
      sent += (unsigned long)len;
      len = (len % 37U) + 1U;
    }
    else
    {
      s_refused++;
      yield_cpu();
    }
  }
}

static void reader(void)
{
  uint8_t buf[23];

  while (s_received < TOTAL_BYTES)
  {
    size_t n = owlink_ring_get(&s_ring, buf, sizeof(buf));
    size_t i;

    for (i = 0U; i < n; i++)
    {
      if (buf[i] != (uint8_t)(s_received + i))
      {
        s_bad++;
      }
    }
    s_received += (unsigned long)n;
    if (n == 0U)
    {
      yield_cpu();
    }
  }
}

#if defined(_WIN32)
static DWORD WINAPI writer_main(LPVOID arg)
{
  (void)arg;
  writer();
  return 0U;
}

static DWORD WINAPI reader_main(LPVOID arg)
{
  (void)arg;
  reader();
  return 0U;
}
#else
static void *writer_main(void *arg)
{
  (void)arg;
  writer();
  return NULL;
}

static void *reader_main(void *arg)
{
  (void)arg;
  reader();
  return NULL;
}
#endif

int main(void)
{
  bool ok = (owlink_ring_init(&s_ring, s_storage, RING_SIZE) == OWLINK_OK);

  printf("OpenWiFiLink ring under two threads\n");
  if (ok)
  {
#if defined(_WIN32)
    HANDLE w = CreateThread(NULL, 0U, writer_main, NULL, 0U, NULL);
    HANDLE r = CreateThread(NULL, 0U, reader_main, NULL, 0U, NULL);

    ok = (w != NULL) && (r != NULL);
    if (w != NULL)
    {
      (void)WaitForSingleObject(w, INFINITE);
      (void)CloseHandle(w);
    }
    if (r != NULL)
    {
      (void)WaitForSingleObject(r, INFINITE);
      (void)CloseHandle(r);
    }
#else
    pthread_t w;
    pthread_t r;
    bool w_ok = (pthread_create(&w, NULL, writer_main, NULL) == 0);
    bool r_ok = (pthread_create(&r, NULL, reader_main, NULL) == 0);

    ok = w_ok && r_ok;
    if (w_ok)
    {
      (void)pthread_join(w, NULL);
    }
    if (r_ok)
    {
      (void)pthread_join(r, NULL);
    }
#endif
  }
  ok = ok && (s_received == TOTAL_BYTES) && (s_bad == 0UL) && (owlink_ring_used(&s_ring) == 0U);
  printf("  %s: V11 threads (%lu bytes, %lu out of order, %lu puts refused)\n",
         ok ? "PASS" : "FAIL", s_received, s_bad, s_refused);

  return ok ? 0 : 1;
}
