# OpenWiFiLink RTOS extensions

The core and the Wi-Fi ports know no RTOS. Under an RTOS, the application gives the manager
a lock (`owlink_set_lock()`), and a port that sees Wi-Fi events wakes the task that polls
through a wake hook (`owlink_wake_fn_t`). Each file pair here adapts one RTOS's primitives to
both, as [microlog's extensions](https://github.com/an-dr/microlog/tree/main/extensions) do
for its lock. The application creates the mutex and the wake object itself, statically where
the RTOS can.

| Extension | Lock | Wake (the hook) | Wait | Wake from an interrupt |
|---|---|---|---|---|
| [FreeRTOS](owlink_rtos_freertos.h) | `SemaphoreHandle_t` (mutex) | task notification `OWLINK_FREERTOS_NOTIFY_INDEX` | `owlink_freertos_wait(ms)` | `owlink_freertos_wake_from_isr` |
| [CMSIS-RTOS2](owlink_rtos_cmsis.h) | `osMutexId_t` | thread flag `OWLINK_CMSIS_WAKE_FLAG` | `owlink_cmsis_wait(ms)` | the same adapter |
| [ThreadX](owlink_rtos_threadx.h) | `TX_MUTEX *` | `TX_SEMAPHORE *`, ceiling 1 | `owlink_threadx_wait(sem, ms)` | the same adapter |
| [Zephyr](owlink_rtos_zephyr.h) | `struct k_mutex *` | `struct k_sem *`, limit 1 | `owlink_zephyr_wait(sem, ms)` | the same adapter |
| [pthread](owlink_rtos_pthread.h) | `pthread_mutex_t *` | `owlink_pthread_wake_t *` | `owlink_pthread_wait(wake, ms)` | (host) |
| [Win32](owlink_rtos_win32.h) | `SRWLOCK *` | auto-reset event `HANDLE` | `owlink_win32_wait(event, ms)` | (host) |

Every extension has the same three parts:

- **lock:** `owlink_<name>_lock(void *mutex, bool lock)`, the adapter (public, so it can be
  wrapped), and `owlink_<name>_lock_enable(&wifi, mutex)`, which calls `owlink_set_lock()`.
  Call it after `owlink_init()` and before another task uses the manager.
- **wake:** `owlink_<name>_wake(void *arg)`, given to the port's `..._set_wake()`.
- **wait:** `owlink_<name>_wait(..., ms)`, which blocks the polling task until a wake or `ms`
  and says whether it was woken. Milliseconds round up to ticks, at least one, so a 0 never
  spins.

So the polling loop is the same everywhere:

```c
for (;;)
{
  uint32_t ms = owlink_poll(&wifi);
  /* ... the task's own work ... */
  if (owlink_freertos_wait(ms))   /* or owlink_zephyr_wait(&s_wake, ms), ... */
  {
    owlink_wake(&wifi);
  }
}
```

Each header has a usage block for its RTOS.

## Building

- **CMake:** `add_subdirectory(<OpenWiFiLink>/extensions owlink_extensions)` (or the
  repository's root, which adds this folder), then link `owlink_rtos_<name>` next to the
  core. The libraries are INTERFACE: the source compiles in your target, with your RTOS's
  include paths and configuration. `owlink_rtos_pthread` and `owlink_rtos_win32` exist only
  in a build for the host itself.
- **ESP-IDF:** the `owlink` component (`ports/esp_idf/owlink`) already compiles the FreeRTOS
  extension.
- **Anything else** (Zephyr's `target_sources(app ...)`, a vendor IDE): add
  `owlink_rtos_<name>.c` and this folder's path.
- **Not packaged:** the Arduino library and the PlatformIO package carry only `src/`.

## Adding one

1. `owlink_rtos_<name>.h` / `.c`, depending only on `owlink.h` and the RTOS's own headers.
2. The three parts above, with the same names and argument order (the hook's argument first,
   as everywhere in OpenWiFiLink). The lock waits as long as it takes and is never taken
   from an interrupt; the manager never nests it, so a plain mutex is enough. The wake
   returns at once and never blocks.
3. A usage block in the header, a row in the table above, and the INTERFACE library in
   [CMakeLists.txt](CMakeLists.txt).
