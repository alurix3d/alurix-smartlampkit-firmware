// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock freertos/queue.h for host unit tests (BUG-289).
 *
 * Empty by design, like FreeRTOS.h and task.h beside it: each suite supplies
 * the queue behaviour it needs. test_event_log_persist.c provides a real
 * fixed-capacity FIFO so the event log writer can be drained deterministically.
 */

#pragma once
