/**
 * @file test_observability.c
 * @brief Unit tests for BlockForge Observability, Metrics Registry, and Prometheus Server.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "blockforge/histogram.h"
#include "blockforge/metrics.h"
#include "blockforge/metrics_server.h"
#include "test_framework.h"

static void test_histogram_creation_and_bounds(void)
{
    bf_histogram_t *hist = NULL;
    ASSERT_EQ(bf_histogram_create(&hist), BF_STATUS_OK);
    ASSERT_TRUE(hist != NULL);

    ASSERT_EQ(bf_histogram_percentile(hist, 50.0), 0ULL);

    bf_histogram_record(hist, 0ULL);
    ASSERT_EQ(bf_histogram_percentile(hist, 0.0), 0ULL);

    bf_histogram_record(hist, 100ULL);
    bf_histogram_record(hist, 10000ULL);
    bf_histogram_record(hist, 1000000ULL);
    bf_histogram_record(hist, 1000000000ULL);

    ASSERT_EQ(atomic_load(&hist->count), 5ULL);

    bf_latency_stats_t stats;
    bf_histogram_snapshot(hist, 1000000000ULL, 4096ULL * 5ULL, &stats);
    ASSERT_EQ(stats.count, 5ULL);
    ASSERT_EQ(stats.min_ns, 0ULL);
    ASSERT_EQ(stats.max_ns, 1000000000ULL);
    ASSERT_TRUE(stats.iops > 0.0);

    /* Test reset */
    bf_histogram_reset(hist);
    ASSERT_EQ(atomic_load(&hist->count), 0ULL);
    ASSERT_EQ(bf_histogram_percentile(hist, 50.0), 0ULL);

    bf_histogram_destroy(hist);
}

static void test_histogram_percentile_accuracy(void)
{
    bf_histogram_t *hist = NULL;
    ASSERT_EQ(bf_histogram_create(&hist), BF_STATUS_OK);

    /* Record 1,000 samples uniformly distributed: 1 us, 2 us, ..., 1000 us */
    const uint64_t num_samples = 1000ULL;
    for (uint64_t i = 1ULL; i <= num_samples; i++) {
        bf_histogram_record(hist, i * 1000ULL);
    }

    ASSERT_EQ(atomic_load(&hist->count), num_samples);

    uint64_t p50 = bf_histogram_percentile(hist, 50.0);
    uint64_t p90 = bf_histogram_percentile(hist, 90.0);
    uint64_t p95 = bf_histogram_percentile(hist, 95.0);
    uint64_t p99 = bf_histogram_percentile(hist, 99.0);

    /* Expected: p50 ~ 500 us (500,000 ns). Check within 25% logarithmic bucket margin */
    ASSERT_TRUE(p50 >= 350000ULL && p50 <= 650000ULL);
    /* Expected: p90 ~ 900 us (900,000 ns) */
    ASSERT_TRUE(p90 >= 700000ULL && p90 <= 1100000ULL);
    /* Expected: p99 ~ 990 us (990,000 ns) */
    ASSERT_TRUE(p99 >= 750000ULL && p99 <= 1200000ULL);

    /* Percentile monotonicity */
    ASSERT_TRUE(p50 <= p90);
    ASSERT_TRUE(p90 <= p95);
    ASSERT_TRUE(p95 <= p99);

    /* Test cumulative count_le */
    uint64_t count_at_500us = bf_histogram_count_le(hist, 500000ULL);
    ASSERT_TRUE(count_at_500us >= 400ULL && count_at_500us <= 600ULL);

    uint64_t count_at_1000us = bf_histogram_count_le(hist, 1000000ULL);
    ASSERT_EQ(count_at_1000us, num_samples);

    bf_histogram_destroy(hist);
}

typedef struct thread_worker_arg {
    bf_histogram_t *hist;
    uint32_t ops_per_thread;
    uint64_t base_val_ns;
} thread_worker_arg_t;

static void *histogram_worker_thread(void *arg)
{
    thread_worker_arg_t *w = (thread_worker_arg_t *)arg;
    for (uint32_t i = 0U; i < w->ops_per_thread; i++) {
        bf_histogram_record(w->hist, w->base_val_ns + (uint64_t)i);
    }
    return NULL;
}

static void test_histogram_concurrent_atomic_recording(void)
{
    bf_histogram_t *hist = NULL;
    ASSERT_EQ(bf_histogram_create(&hist), BF_STATUS_OK);

    const uint32_t num_threads = 4U;
    const uint32_t ops_per_thread = 25000U;
    pthread_t threads[4];
    thread_worker_arg_t args[4];

    for (uint32_t i = 0U; i < num_threads; i++) {
        args[i].hist = hist;
        args[i].ops_per_thread = ops_per_thread;
        args[i].base_val_ns = (uint64_t)(i * 10000U);
        ASSERT_EQ(pthread_create(&threads[i], NULL, histogram_worker_thread, &args[i]), 0);
    }

    for (uint32_t i = 0U; i < num_threads; i++) {
        (void)pthread_join(threads[i], NULL);
    }

    uint64_t expected_total = (uint64_t)num_threads * (uint64_t)ops_per_thread;
    ASSERT_EQ(atomic_load(&hist->count), expected_total);

    bf_histogram_destroy(hist);
}

static void test_metrics_registry_counters_and_gauges(void)
{
    bf_metrics_registry_t *reg = NULL;
    ASSERT_EQ(bf_metrics_registry_create(&reg), BF_STATUS_OK);
    ASSERT_TRUE(reg != NULL);

    bf_metrics_inc_io_read(reg, 4096ULL, 1200ULL);
    bf_metrics_inc_io_read(reg, 4096ULL, 1800ULL);
    bf_metrics_inc_io_write(reg, 8192ULL, 2500ULL);
    bf_metrics_inc_io_fsync(reg, 50000ULL);
    bf_metrics_inc_io_error(reg);

    ASSERT_EQ(bf_metrics_get_read_ops(reg), 2ULL);
    ASSERT_EQ(bf_metrics_get_write_ops(reg), 1ULL);
    ASSERT_EQ(bf_metrics_get_fsync_ops(reg), 1ULL);
    ASSERT_EQ(bf_metrics_get_read_bytes(reg), 8192ULL);
    ASSERT_EQ(bf_metrics_get_write_bytes(reg), 8192ULL);
    ASSERT_EQ(bf_metrics_get_io_errors(reg), 1ULL);

    bf_metrics_set_inflight(reg, 5);
    bf_metrics_set_queue_depth(reg, 16);
    ASSERT_EQ(bf_metrics_get_inflight(reg), 5);
    ASSERT_EQ(bf_metrics_get_queue_depth(reg), 16);

    bf_metrics_inc_cache_hit(reg);
    bf_metrics_inc_cache_hit(reg);
    bf_metrics_inc_cache_miss(reg);
    ASSERT_EQ(bf_metrics_get_cache_hits(reg), 2ULL);
    ASSERT_EQ(bf_metrics_get_cache_misses(reg), 1ULL);

    bf_metrics_registry_destroy(reg);
}

static void test_prometheus_exporter_formatting(void)
{
    bf_metrics_registry_t *reg = NULL;
    ASSERT_EQ(bf_metrics_registry_create(&reg), BF_STATUS_OK);

    bf_metrics_inc_io_read(reg, 4096ULL, 5000ULL);
    bf_metrics_inc_io_write(reg, 4096ULL, 12000ULL);
    bf_metrics_inc_cache_hit(reg);
    bf_metrics_inc_wal_record(reg, 512ULL);
    bf_metrics_inc_integrity_healed(reg);

    char buf[16384];
    memset(buf, 0, sizeof(buf));
    size_t written = 0U;

    ASSERT_EQ(bf_metrics_export_prometheus(reg, buf, sizeof(buf), &written), BF_STATUS_OK);
    ASSERT_TRUE(written > 0U);

    /* Verify OpenMetrics text specifications */
    ASSERT_TRUE(strstr(buf, "# HELP bf_io_ops_total") != NULL);
    ASSERT_TRUE(strstr(buf, "# TYPE bf_io_ops_total counter") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_io_ops_total{op=\"read\"} 1") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_io_ops_total{op=\"write\"} 1") != NULL);

    ASSERT_TRUE(strstr(buf, "# HELP bf_io_latency_seconds") != NULL);
    ASSERT_TRUE(strstr(buf, "# TYPE bf_io_latency_seconds histogram") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_io_latency_seconds_bucket{op=\"read\",le=") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_io_latency_seconds_bucket{op=\"read\",le=\"+Inf\"} 1") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_io_latency_seconds_count{op=\"read\"} 1") != NULL);

    ASSERT_TRUE(strstr(buf, "bf_cache_hits_total 1") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_wal_records_total 1") != NULL);
    ASSERT_TRUE(strstr(buf, "bf_integrity_healed_total 1") != NULL);

    /* Buffer too small check */
    char tiny[32];
    ASSERT_EQ(bf_metrics_export_prometheus(reg, tiny, sizeof(tiny), &written), BF_ERR_NO_MEM);

    bf_metrics_registry_destroy(reg);
}

/*
 * The server may send headers and body in separate write() calls, so a single
 * read() can return a partial response. Read until the server closes the
 * connection (requests use "Connection: close").
 */
static ssize_t read_full_response(int fd, char *buf, size_t cap)
{
    size_t total = 0U;
    while (total < cap - 1U) {
        ssize_t n = read(fd, buf + total, cap - 1U - total);
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    buf[total] = '\0';
    return (ssize_t)total;
}

static void test_embedded_http_server(void)
{
    bf_metrics_registry_t *reg = NULL;
    ASSERT_EQ(bf_metrics_registry_create(&reg), BF_STATUS_OK);

    bf_metrics_inc_io_read(reg, 4096ULL, 3500ULL);
    bf_metrics_inc_io_write(reg, 4096ULL, 7500ULL);

    bf_metrics_server_config_t srv_cfg;
    memset(&srv_cfg, 0, sizeof(srv_cfg));
    srv_cfg.port = 0U; /* Ephemeral port */
    srv_cfg.bind_addr = "127.0.0.1";
    srv_cfg.registry = reg;

    bf_metrics_server_t *server = NULL;
    ASSERT_EQ(bf_metrics_server_start(&srv_cfg, &server), BF_STATUS_OK);
    ASSERT_TRUE(server != NULL);

    uint16_t port = bf_metrics_server_get_port(server);
    ASSERT_TRUE(port > 0U);

    /* Test 1: Query GET /metrics over TCP socket */
    int client_fd = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(client_fd >= 0);

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    ASSERT_TRUE(inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr) > 0);

    if (connect(client_fd, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        if (errno == EPERM || errno == EACCES) {
            printf("    [NOTE] Loopback network connect restricted by sandbox (errno=%d); skipping "
                   "live HTTP socket test\n",
                   errno);
            (void)close(client_fd);
            bf_metrics_server_stop(server);
            bf_metrics_registry_destroy(reg);
            return;
        }
        ASSERT_EQ(0, -1);
    }

    const char *req = "GET /metrics HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    ASSERT_EQ(write(client_fd, req, strlen(req)), (ssize_t)strlen(req));

    char resp[16384];
    memset(resp, 0, sizeof(resp));
    ssize_t n_read = read_full_response(client_fd, resp, sizeof(resp));
    ASSERT_TRUE(n_read > 0);
    (void)close(client_fd);

    ASSERT_TRUE(strstr(resp, "HTTP/1.1 200 OK") != NULL);
    ASSERT_TRUE(strstr(resp, "Content-Type: text/plain; version=0.0.4") != NULL);
    ASSERT_TRUE(strstr(resp, "bf_io_ops_total{op=\"read\"} 1") != NULL);

    /* Test 2: Query GET /health */
    client_fd = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(client_fd >= 0);
    ASSERT_EQ(connect(client_fd, (struct sockaddr *)&sin, sizeof(sin)), 0);

    const char *health_req = "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    ASSERT_EQ(write(client_fd, health_req, strlen(health_req)), (ssize_t)strlen(health_req));

    memset(resp, 0, sizeof(resp));
    n_read = read_full_response(client_fd, resp, sizeof(resp));
    ASSERT_TRUE(n_read > 0);
    (void)close(client_fd);

    ASSERT_TRUE(strstr(resp, "HTTP/1.1 200 OK") != NULL);
    ASSERT_TRUE(strstr(resp, "BlockForge Engine") != NULL);

    /* Stop server */
    bf_metrics_server_stop(server);
    bf_metrics_registry_destroy(reg);
}

int main(void)
{
    TEST_SUITE_INIT("Observability, Metrics Registry & Prometheus Exporter");

    RUN_TEST(test_histogram_creation_and_bounds);
    RUN_TEST(test_histogram_percentile_accuracy);
    RUN_TEST(test_histogram_concurrent_atomic_recording);
    RUN_TEST(test_metrics_registry_counters_and_gauges);
    RUN_TEST(test_prometheus_exporter_formatting);
    RUN_TEST(test_embedded_http_server);

    TEST_SUITE_SUMMARY();
}
