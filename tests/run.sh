#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g \
  -fsanitize=address,undefined -I../main ../main/tracker.c ../main/power_policy.c core_test.c -lcrypto -o build/core_test
ASAN_OPTIONS=detect_leaks=0 ./build/core_test
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  ../main/sms_pdu.c pdu_test.c -o build/pdu_test
ASAN_OPTIONS=detect_leaks=0 ./build/pdu_test
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Ifakes -I../main ../main/tracker.c ../main/power_policy.c ../main/runtime.c ../main/settings_report.c runtime_test.c -lcrypto -o build/runtime_test
ASAN_OPTIONS=detect_leaks=0 ./build/runtime_test
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -DTRACKER_LOG_TEST -Ifakes -I../main ../main/modem.c ../main/sms_pdu.c modem_test.c -lm -o build/modem_test
ASAN_OPTIONS=detect_leaks=0 ./build/modem_test
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -DTRACKER_TCALL -DTRACKER_LOG_TEST -Dtime=test_clock -Ifakes -I../main ../main/modem.c ../main/sms_pdu.c modem_test.c -lm -o build/tcall_modem_test
ASAN_OPTIONS=detect_leaks=0 ./build/tcall_modem_test
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  ../main/flash_ring.c flash_ring_test.c -o build/flash_ring_test
ASAN_OPTIONS=detect_leaks=0 ./build/flash_ring_test
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Dfsync=test_fsync -Dfopen=test_fopen -Ijournal_fakes -Ifakes -I../main \
  ../main/journal.c ../main/flash_ring.c journal_test.c -o build/journal_test
for scenario in sd flash failover none; do
  ASAN_OPTIONS=detect_leaks=0 ./build/journal_test "$scenario"
done
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Iqueue_fakes -Ifakes -I../main -I../managed_components/espressif__cjson/cJSON \
  upload_queue_test.c ../main/flash_ring.c ../managed_components/espressif__cjson/cJSON/cJSON.c -lm -o build/upload_queue_test
ASAN_OPTIONS=detect_leaks=0 ./build/upload_queue_test

protobuf="${IDF_PATH:-$HOME/.esp-idf}/components/protobuf-c/protobuf-c"
wire=(-std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -Ifakes -I../main
  -I../managed_components/espressif__cjson/cJSON -I"$protobuf" "$protobuf/protobuf-c/protobuf-c.c"
  ../main/telemetry.pb-c.c ../main/telemetry.c ../managed_components/espressif__cjson/cJSON/cJSON.c)
cc -Iuploader_fakes -DTRACKER_LOG_TEST -Dtime=test_clock "${wire[@]}" ../main/uploader.c ../main/device_link.c ../main/energy_policy.c ../main/motion_policy.c uploader_test.c -lm -lcrypto -o build/uploader_test
ASAN_OPTIONS=detect_leaks=0 ./build/uploader_test
cc "${wire[@]}" telemetry_test.c -lm -lcrypto -o build/telemetry_test
TZ=UTC0 ASAN_OPTIONS=detect_leaks=0 ./build/telemetry_test
cmp telemetry.hex build/telemetry.hex
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -Iuploader_fakes -Ifakes -I../main \
  -DTRACKER_LOG_TEST -Dtime=test_clock ../main/device_tls.c device_tls_test.c -o build/device_tls_test
ASAN_OPTIONS=detect_leaks=0 ./build/device_tls_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  -Ifakes -Iuploader_fakes ../main/power_policy.c ../main/energy_policy.c ../main/motion_policy.c power_policy_test.c -lm -o build/power_policy_test
ASAN_OPTIONS=detect_leaks=0 ./build/power_policy_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  -I../managed_components/espressif__cjson/cJSON ota_policy_test.c \
  ../managed_components/espressif__cjson/cJSON/cJSON.c -lm -o build/ota_policy_test
ASAN_OPTIONS=detect_leaks=0 ./build/ota_policy_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  ../main/motion_policy.c motion_policy_test.c -lm -o build/motion_policy_test
ASAN_OPTIONS=detect_leaks=0 ./build/motion_policy_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  ../main/retry_policy.c retry_policy_test.c -o build/retry_policy_test
ASAN_OPTIONS=detect_leaks=0 ./build/retry_policy_test
cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
  -Isignature_fakes -I../main ../main/ota_signature.c ota_signature_test.c -lcrypto -o build/ota_signature_test
ASAN_OPTIONS=detect_leaks=0 ./build/ota_signature_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main \
  ../main/status_led_policy.c ../main/power_policy.c status_led_policy_test.c -o build/status_led_policy_test
ASAN_OPTIONS=detect_leaks=0 ./build/status_led_policy_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -Ifakes -I../main \
  ../main/cloud.c cloud_test.c -lcrypto -o build/cloud_test
ASAN_OPTIONS=detect_leaks=0 ./build/cloud_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -DTRACKER_TCALL \
  -Ifakes -I../main ../main/motion_policy.c a7670_test.c -lm -o build/a7670_test
ASAN_OPTIONS=detect_leaks=0 ./build/a7670_test

cc -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I../main cmux_test.c -o build/cmux_test
ASAN_OPTIONS=detect_leaks=0 ./build/cmux_test
