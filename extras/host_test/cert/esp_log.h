/*
 * Ported from esp-idf-dashio: cert/host_test/esp_log.h @ 3cec585
 * Changes: none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/* esp_log.h for the host tests: to stderr, or nothing with CERT_TEST_QUIET */
#pragma once

#include <stdio.h>

#ifdef CERT_TEST_QUIET
#define CERT_TEST_LOG(level, tag, fmt, ...) do { (void)(tag); } while (0)
#else
#define CERT_TEST_LOG(level, tag, fmt, ...) fprintf(stderr, level " (%s) " fmt "\n", tag, ##__VA_ARGS__)
#endif

#define ESP_LOGE(tag, fmt, ...) CERT_TEST_LOG("E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) CERT_TEST_LOG("W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) CERT_TEST_LOG("I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) do { } while (0)
