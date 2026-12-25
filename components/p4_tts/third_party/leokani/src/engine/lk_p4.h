/* Leokani engine. MIT, Milliwatt Labs. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "lk_q8.h"

typedef struct {
    uint64_t fetch_cyc;
    uint64_t dot_cyc;
    uint64_t xcopy_cyc;
    uint64_t bytes;
    uint64_t macs;
    uint32_t calls;
} lk_p4_cls;

typedef struct {
    lk_p4_cls cls[2][2];
    int64_t stage_us[16];
} lk_p4_prof;

int lk_p4_reserve_sram(size_t bytes);
void lk_p4_set_worker(int core, int prio);
int lk_p4_init(const lk_model *m, int cores);
void lk_p4_set_dynamic(int on);
void lk_p4_join_stats(uint32_t *dispatches, uint32_t *cancelled);
int lk_p4_dynamic(void);
void lk_p4_set_model(const lk_model *m);
void lk_p4_set_cores(int cores);
int lk_p4_cores(void);
void lk_p4_set_simd(int on);
int lk_p4_simd(void);
void lk_p4_set_inplace(int on);
int lk_p4_inplace(void);
size_t lk_p4_sram_bytes(void);
size_t lk_p4_split_bytes(void);

void lk_p4_prof_reset(void);
const lk_p4_prof *lk_p4_prof_get(void);

int32_t lk_p4_dot_s16s8(const int16_t *x, const int8_t *w, int n);
int lk_p4_selftest(void);

void lk_p4_set_fft_c(int on);
int lk_p4_fft_c(void);
