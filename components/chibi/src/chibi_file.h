/* The model file, as tools/convert_chibi_tts.py writes it. */
#pragma once

#include <stdint.h>

enum { TENSOR_F32 = 0, TENSOR_Q8 = 1, TENSOR_BYTES = 2 };

typedef struct {
    char magic[4];              /* "CHT1" */
    uint32_t version, tensors, zero;
} file_head_t;

typedef struct {
    uint32_t channels, heads, feedforward, kernel, encoder_layers, prosody_layers, acoustic_layers, predictor, hop,
        sample_rate, synth_fft, synth_hop, noise_fft, noise_hop, cep_causal, cep_anti, noise_cep, max_tokens,
        max_frames, phase_smooth;
    float harmonic_limit, f0_min, f0_max, pitch_reference, phase_start, phase_full;
} config_t;

typedef struct {
    char name[40];
    uint32_t kind, rows, columns, offset;
} file_tensor_t;

enum { SYMBOL_PHONE = 1, SYMBOL_VOWEL = 2, SYMBOL_EDGE = 4 };
