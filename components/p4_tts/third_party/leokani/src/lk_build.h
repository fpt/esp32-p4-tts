/* Leokani: which engine port this build compiles. MIT.
 * ESP32-P4: PIE kernels (engine/lk_dot_p4.S.inc), ESP32-S3: S3 kernels (engine/lk_dot_s3.S.inc), anything with
 * -DLEOKANI_SIMD=0: the portable C engine. All three give the same integers. */
#ifndef LK_BUILD_H
#define LK_BUILD_H
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif
#ifndef LEOKANI_SIMD
#define LEOKANI_SIMD 1
#endif
#if defined(CONFIG_IDF_TARGET_ESP32P4) && LEOKANI_SIMD
#define LK_USE_P4 1
#define LK_HAVE_P4_DOT 1
#define LK_PORT_LINEAR 1
#define LK_PORT_PAR 1
#elif defined(CONFIG_IDF_TARGET_ESP32S3) && LEOKANI_SIMD
#define LK_USE_S3 1
#define LK_PORT_LINEAR 1
#define LK_PORT_PAR 1
#endif
#endif
