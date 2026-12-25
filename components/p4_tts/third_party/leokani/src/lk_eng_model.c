/* Leokani engine: compiles engine/lk_model.c.inc. MIT. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off")  /* no fused multiply-add in the float tail */
#endif
#include "lk_build.h"
#include "engine/lk_model.c.inc"
