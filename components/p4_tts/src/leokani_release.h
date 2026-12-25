#pragma once

/* Gives back what lk_p4_init() and lk_p4_reserve_sram() took: internal RAM and the worker. Nothing may be speaking. */
void leokani_release(void);
