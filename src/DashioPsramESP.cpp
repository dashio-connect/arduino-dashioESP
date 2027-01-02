/*
 DashioPsramESP.cpp - dashUsePSRAM(): mbedTLS and larger allocations in PSRAM (ESP32 with PSRAM).
 Created by C. Tuffnell, Dashio Connect Limited

 For more information, visit: https://dashio.io/documents/

 MIT License

 Copyright (c) 2026 Craig Tuffnell, DashIO Connect Limited

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in all
 copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 SOFTWARE.
*/

#ifdef ESP32

// Its own file, so a sketch that doesn't call dashUsePSRAM() links none of it (decision 22)

#include "DashioESP.h"

#if CONFIG_SPIRAM
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "mbedtls/platform.h"

// Allocations of this size or more go to PSRAM first (the core's default is 4096, CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL)
static const size_t DASH_PSRAM_MALLOC_LIMIT = 512;

// mbedTLS's allocator: PSRAM first, then internal RAM. The core's own one takes internal RAM only
// (CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC); ESP-IDF supports mbedTLS in PSRAM (CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC)
static void *dashPsramCalloc(size_t n, size_t size) {
    return heap_caps_calloc_prefer(n, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

bool dashUsePSRAM() {
    if (!esp_psram_is_initialized()) {
        return false;
    }
    // heap_caps_free() frees from either heap, so blocks mbedTLS took before this call are freed correctly
    if (mbedtls_platform_set_calloc_free(dashPsramCalloc, heap_caps_free) != 0) {
        return false;
    }
    heap_caps_malloc_extmem_enable(DASH_PSRAM_MALLOC_LIMIT);
    return true;
}

#else

bool dashUsePSRAM() {
    return false; // No PSRAM support for this chip in the core (ESP32-C3, C6, H2)
}

#endif
#endif
