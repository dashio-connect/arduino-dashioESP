#!/bin/sh
# Host tests for the copies of esp-idf-dashio's session security (the shared Dashio library's src/sec/, with
# DashioESP's src/sec/sec_crypto_mbedtls.cpp) and device certificates (src/cert/): esp-idf-dashio's own tests, run
# against these copies. Needs a C/C++ compiler, openssl and ESP-IDF's
# mbedTLS source ($IDF_PATH), which is built once with its default configuration and kept in $OUT.mbedtls.
# Adapted from esp-idf-dashio's sec/host_test/run.sh and cert/host_test/run.sh.
set -e
cd "$(dirname "$0")"
SRC=../../src
DASHIO=../../../Dashio/src # the shared Dashio library, beside DashioESP
IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf}"
MBEDTLS="$IDF_PATH/components/mbedtls/mbedtls"
OUT="${TMPDIR:-/tmp}/dashioesp_host_test"
# macOS: xcode-select can point at a removed Xcode; fall back to the Command Line Tools
if ! cc --version >/dev/null 2>&1 && [ -d /Library/Developer/CommandLineTools ]; then
	export DEVELOPER_DIR=/Library/Developer/CommandLineTools
fi
mkdir -p "$OUT.mbedtls"

# mbedTLS as it comes, without the sanitizers (they make the curve arithmetic slow)
for src in "$MBEDTLS"/library/*.c; do
	obj="$OUT.mbedtls/$(basename "$src" .c).o"
	if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
		cc -std=gnu11 -O1 -w -I"$MBEDTLS/include" -c "$src" -o "$obj"
	fi
done

FLAGS="-std=gnu++17 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-missing-field-initializers"

echo "== sec"
# The session security reaches its crypto only through dashio_sec_crypto.hpp: no file in Dashio's sec/ may call or
# include mbedTLS or std::mutex (as esp-idf-dashio's sec/host_test/run.sh checks), so another library supplies its own crypto file
if grep -lE 'mbedtls[_/]|MBEDTLS_|std::mutex|<mutex>' $DASHIO/sec/*; then
	echo "FAILED: mbedTLS or std::mutex used in Dashio's sec/ (files above)"
	exit 1
fi
c++ $FLAGS ${SEC_TEST_FLAGS:--DSEC_TEST_QUIET} -Isec -I$DASHIO -I$DASHIO/sec -I"$MBEDTLS/include" \
	sec/test_main.cpp $DASHIO/sec/dashio_security.cpp $DASHIO/sec/dashio_sec_keys.cpp $SRC/sec/sec_crypto_mbedtls.cpp \
	"$OUT.mbedtls"/*.o -o "$OUT.sec"
"$OUT.sec"

echo "== cert"
# The certificate store reaches its crypto and lock only through dashio_cert_crypto.hpp: no file in src/cert/ but
# cert_crypto_mbedtls.cpp may call or include mbedTLS or std::mutex (as esp-idf-dashio's cert/host_test/run.sh checks),
# so another library supplies its own crypto file
if grep -lE 'mbedtls[_/]|MBEDTLS_|std::mutex|<mutex>' $SRC/cert/* | grep -v 'cert_crypto_mbedtls.cpp$'; then
	echo "FAILED: mbedTLS or std::mutex used outside cert_crypto_mbedtls.cpp in src/cert/ (files above)"
	exit 1
fi
c++ $FLAGS ${CERT_TEST_FLAGS:--DCERT_TEST_QUIET} -Icert -I$SRC/cert -I"$MBEDTLS/include" \
	cert/test_main.cpp $SRC/cert/dashio_cert.cpp $SRC/cert/cert_crypto_mbedtls.cpp "$OUT.mbedtls"/*.o -o "$OUT.cert"
"$OUT.cert" "$OUT.csr.der"
# The device's request, checked by another implementation
openssl req -inform DER -in "$OUT.csr.der" -noout -verify -subject 2>&1
