// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal captive DNS task lifecycle (SP-10)
 *
 * REQ §6.13 (captive DNS): the server can be stopped and started again.
 * Two lifecycle bugs in dns_server.c:
 *   1. dns_server_stop() closed the socket to wake the task blocked in
 *      recvfrom(); the task then closed the same descriptor a second time.
 *      Stop runs as the AP is torn down for a download, while the download
 *      task opens its TLS socket — which can be handed that very number.
 *   2. The task's early exits (no AP netif, socket() failed) left
 *      s_dns_task pointing at a deleted task, so dns_server_start() never
 *      started a new one and dns_server_stop() deleted a freed handle.
 *   3. The task made its own socket, so a stop between its socket() and the
 *      hand-over to s_sock found nothing to close and deleted a task that
 *      held a bound descriptor: leaked, and the next start's bind failed.
 *      The socket is now made in dns_server_start(), before the task.
 *
 * Compiles the REAL firmware/setup-portal/src/dns_server.c by #include,
 * after shimming the FreeRTOS, esp_netif and lwIP calls it makes (the
 * test_boot_validate.c pattern). The reply builder it calls is the real
 * dns_reply.c, covered on its own by test_dns_reply.c.
 */

#include "unity.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "esp_err.h"
#include "dns_server.h"

/* ---- FreeRTOS shims --------------------------------------------------- */

typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
#define pdMS_TO_TICKS(ms) (ms)
#define pdPASS 1

static TaskFunction_t s_created_fn;
static int s_tasks_created;
static int s_deletes_of_other;
static int s_leaks;
static bool fd_held_unpublished(void);   /* defined after the #include */

static int xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, int prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)arg; (void)prio;
    s_created_fn = fn;          /* not run: the test calls it */
    s_tasks_created++;
    *out = (TaskHandle_t)(uintptr_t)(0x1000 + s_tasks_created);
    return pdPASS;
}
static void vTaskDelete(TaskHandle_t t)
{
    if (t != NULL) {
        s_deletes_of_other++;
        /* Deleting another task while an open descriptor is not in s_sock
         * (where stop or the next start could close it) leaks it. */
        if (fd_held_unpublished()) s_leaks++;
    }
}
static void vTaskDelay(uint32_t ticks) { (void)ticks; }

/* ---- esp_netif shims -------------------------------------------------- */

typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip, netmask, gw; } esp_netif_ip_info_t;
typedef struct esp_netif_obj esp_netif_t;
#define IPSTR "%d.%d.%d.%d"
#define IP2STR(a) 0, 0, 0, 0

static bool s_have_ap_netif;
static esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key)
{
    (void)key;
    return s_have_ap_netif ? (esp_netif_t *)(uintptr_t)0x2000 : NULL;
}
static esp_err_t esp_netif_get_ip_info(esp_netif_t *n, esp_netif_ip_info_t *ip)
{
    (void)n;
    ip->ip.addr = 0x0104A8C0;   /* 192.168.4.1, network order */
    return ESP_OK;
}

/* ---- lwIP socket shims ------------------------------------------------ */

#define FAKE_FD 54
static int s_socket_result;
static int s_bind_result;
static int s_close_calls_on_fd;
static int s_recv_calls;
static bool s_fd_open;
static bool s_stop_inside_socket;

static int fake_socket(int d, int t, int p)
{
    (void)d; (void)t; (void)p;
    if (s_socket_result >= 0) s_fd_open = true;
    if (s_stop_inside_socket) {
        /* dns_server_stop() on another task, the instant after socket(). */
        s_stop_inside_socket = false;
        dns_server_stop();
    }
    return s_socket_result;
}
static int fake_bind(int s, const struct sockaddr *a, socklen_t l) { (void)s; (void)a; (void)l; return s_bind_result; }
static int fake_close(int fd)
{
    if (fd == FAKE_FD) {
        s_close_calls_on_fd++;
        s_fd_open = false;
    }
    return 0;
}
static int fake_shutdown(int fd, int how) { (void)fd; (void)how; return 0; }
static ssize_t fake_sendto(int s, const void *b, size_t l, int f,
                           const struct sockaddr *a, socklen_t al)
{
    (void)s; (void)b; (void)f; (void)a; (void)al;
    return (ssize_t)l;
}
/* The task is blocked here when dns_server_stop() runs on another task.
 * Single-threaded, that is: stop runs inside the blocked call, then the
 * call returns the error a closed socket gives. */
static ssize_t fake_recvfrom(int s, void *b, size_t l, int f,
                             struct sockaddr *a, socklen_t *al)
{
    (void)s; (void)b; (void)l; (void)f; (void)a; (void)al;
    s_recv_calls++;
    dns_server_stop();
    return -1;
}
static char *fake_inet_ntoa_r(struct in_addr in, char *buf, int len)
{
    (void)in;
    snprintf(buf, (size_t)len, "0.0.0.0");
    return buf;
}

#define socket      fake_socket
#define bind        fake_bind
#define close       fake_close
#define shutdown    fake_shutdown
#define sendto      fake_sendto
#define recvfrom    fake_recvfrom
#define inet_ntoa_r fake_inet_ntoa_r

#include "../../setup-portal/src/dns_server.c"

static bool fd_held_unpublished(void)
{
    return s_fd_open && s_sock != FAKE_FD;
}

void setUp(void)
{
    s_dns_task = NULL;
    s_sock = -1;
    s_created_fn = NULL;
    s_tasks_created = 0;
    s_deletes_of_other = 0;
    s_leaks = 0;
    s_have_ap_netif = true;
    s_socket_result = FAKE_FD;
    s_bind_result = 0;
    s_close_calls_on_fd = 0;
    s_recv_calls = 0;
    s_fd_open = false;
    s_stop_inside_socket = false;
}
void tearDown(void) {}

static void run_started_task(void)
{
    TEST_ASSERT_EQUAL_INT(ESP_OK, dns_server_start());
    TEST_ASSERT_NOT_NULL(s_created_fn);
    s_created_fn(NULL);
}

static void test_stop_closes_the_socket_exactly_once(void)
{
    run_started_task();
    TEST_ASSERT_EQUAL_INT(1, s_recv_calls);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, s_close_calls_on_fd,
        "the descriptor was closed by stop AND by the task — the second "
        "close can hit a socket another task has just been given");
    TEST_ASSERT_EQUAL_INT(-1, s_sock);
    TEST_ASSERT_NULL(s_dns_task);
}

/* A start that cannot open its socket: run the task if one was made (the
 * round-1 design failed inside the task), then check what it left behind. */
static void start_that_fails(void)
{
    TEST_ASSERT_EQUAL_INT(ESP_OK, dns_server_start());   /* app_main ESP_ERROR_CHECKs it */
    if (s_created_fn != NULL) s_created_fn(NULL);
}

static void test_socket_failure_leaves_no_stale_handle(void)
{
    s_socket_result = -1;
    start_that_fails();
    TEST_ASSERT_NULL_MESSAGE(s_dns_task,
        "early exit left s_dns_task set: start() would never start again");
    dns_server_stop();
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, s_deletes_of_other,
        "stop() deleted a task that had already deleted itself");
    s_socket_result = FAKE_FD;
    s_created_fn = NULL;
    dns_server_start();
    TEST_ASSERT_NOT_NULL_MESSAGE(s_created_fn, "start() did not start a new task");
}

static void test_missing_ap_netif_leaves_no_stale_handle(void)
{
    s_have_ap_netif = false;
    start_that_fails();
    TEST_ASSERT_NULL(s_dns_task);
    s_have_ap_netif = true;
    s_created_fn = NULL;
    dns_server_start();
    TEST_ASSERT_NOT_NULL(s_created_fn);
}

static void test_bind_failure_closes_the_socket(void)
{
    s_bind_result = -1;
    start_that_fails();
    TEST_ASSERT_NULL(s_dns_task);
    TEST_ASSERT_EQUAL_INT(1, s_close_calls_on_fd);
    TEST_ASSERT_FALSE(s_fd_open);
    TEST_ASSERT_EQUAL_INT(-1, s_sock);
}

static void test_stop_right_after_socket_leaks_nothing(void)
{
    /* The review's window: stop runs between socket() and the hand-over to
     * s_sock. It must never delete a task that holds an unpublished fd. */
    s_stop_inside_socket = true;
    TEST_ASSERT_EQUAL_INT(ESP_OK, dns_server_start());
    if (s_created_fn != NULL && s_dns_task != NULL) s_created_fn(NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, s_leaks,
        "stop() deleted the DNS task while it held a bound socket "
        "s_sock did not know about: the fd leaks and the next bind fails");
}

static void test_stop_before_the_task_first_runs_closes_the_socket(void)
{
    /* Stop can come before the new task is ever scheduled; it then deletes
     * the task itself, and the descriptor must not go with it. */
    TEST_ASSERT_EQUAL_INT(ESP_OK, dns_server_start());
    dns_server_stop();
    TEST_ASSERT_EQUAL_INT(0, s_leaks);
    TEST_ASSERT_FALSE(s_fd_open);
    TEST_ASSERT_EQUAL_INT(-1, s_sock);
    TEST_ASSERT_NULL(s_dns_task);
}

static void test_restart_after_stop_gets_a_fresh_task(void)
{
    run_started_task();            /* runs, then stopped from inside recvfrom */
    s_created_fn = NULL;
    dns_server_start();
    TEST_ASSERT_NOT_NULL(s_created_fn);
    TEST_ASSERT_EQUAL_INT(2, s_tasks_created);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_stop_closes_the_socket_exactly_once);
    RUN_TEST(test_socket_failure_leaves_no_stale_handle);
    RUN_TEST(test_missing_ap_netif_leaves_no_stale_handle);
    RUN_TEST(test_restart_after_stop_gets_a_fresh_task);
    RUN_TEST(test_bind_failure_closes_the_socket);
    RUN_TEST(test_stop_right_after_socket_leaks_nothing);
    RUN_TEST(test_stop_before_the_task_first_runs_closes_the_socket);
    return UNITY_END();
}
