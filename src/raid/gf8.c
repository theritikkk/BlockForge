/**
 * @file gf8.c
 * @brief Galois Field GF(2^8) Arithmetic Engine & RAID-6 Syndromic Coding (P+Q).
 */

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "blockforge/core.h"
#include "blockforge/raid.h"

/* ========================================================================== */
/* Galois Field GF(2^8) Table Generation (Polynomial: x^8 + x^4 + x^3 + x^2 + 1) */
/* ========================================================================== */

#define BF_GF8_POLY 0x11DU

static uint8_t s_gf_exp[512];
static uint8_t s_gf_log[256];
static uint8_t s_gf_inv[256];
static pthread_once_t s_gf_once = PTHREAD_ONCE_INIT;

static void gf8_init_tables(void)
{
    uint32_t val = 1;
    for (uint32_t i = 0; i < 255; i++) {
        s_gf_exp[i] = (uint8_t)val;
        s_gf_exp[i + 255] = (uint8_t)val;
        s_gf_log[val] = (uint8_t)i;
        val <<= 1;
        if (val & 0x100U) {
            val ^= BF_GF8_POLY;
        }
    }
    s_gf_log[0] = 0;
    s_gf_exp[510] = s_gf_exp[0];
    s_gf_exp[511] = s_gf_exp[1];

    s_gf_inv[0] = 0;
    for (uint32_t i = 1; i < 256; i++) {
        uint32_t log_val = s_gf_log[i];
        s_gf_inv[i] = s_gf_exp[255U - log_val];
    }
}

void bf_gf8_init(void)
{
    pthread_once(&s_gf_once, gf8_init_tables);
}

uint8_t bf_gf8_mul(uint8_t a, uint8_t b)
{
    if (a == 0 || b == 0) {
        return 0;
    }
    bf_gf8_init();
    return s_gf_exp[(uint32_t)s_gf_log[a] + (uint32_t)s_gf_log[b]];
}

uint8_t bf_gf8_div(uint8_t a, uint8_t b)
{
    if (a == 0) {
        return 0;
    }
    if (b == 0) {
        return 0; /* Division by zero defined as 0 */
    }
    bf_gf8_init();
    return s_gf_exp[(uint32_t)s_gf_log[a] + 255U - (uint32_t)s_gf_log[b]];
}

uint8_t bf_gf8_inv(uint8_t a)
{
    bf_gf8_init();
    return s_gf_inv[a];
}

uint8_t bf_gf8_pow2(uint32_t power)
{
    bf_gf8_init();
    return s_gf_exp[power % 255U];
}

void bf_gf8_vec_mul(uint8_t *dst, const uint8_t *src, uint8_t coeff, size_t len)
{
    if (len == 0) {
        return;
    }
    if (coeff == 0) {
        memset(dst, 0, len);
        return;
    }
    if (coeff == 1) {
        if (dst != src) {
            memcpy(dst, src, len);
        }
        return;
    }

    bf_gf8_init();
    uint32_t log_c = s_gf_log[coeff];
    const uint8_t *exp_tbl = &s_gf_exp[log_c];

    for (size_t i = 0; i < len; i++) {
        uint8_t s = src[i];
        dst[i] = (s != 0) ? exp_tbl[s_gf_log[s]] : 0;
    }
}

void bf_gf8_vec_mul_add(uint8_t *dst, const uint8_t *src, uint8_t coeff, size_t len)
{
    if (len == 0 || coeff == 0) {
        return;
    }
    if (coeff == 1) {
        for (size_t i = 0; i < len; i++) {
            dst[i] ^= src[i];
        }
        return;
    }

    bf_gf8_init();
    uint32_t log_c = s_gf_log[coeff];
    const uint8_t *exp_tbl = &s_gf_exp[log_c];

    for (size_t i = 0; i < len; i++) {
        uint8_t s = src[i];
        if (s != 0) {
            dst[i] ^= exp_tbl[s_gf_log[s]];
        }
    }
}

bf_status_t bf_gf8_solve_2x2(uint8_t a11, uint8_t a12,
                             uint8_t a21, uint8_t a22,
                             uint8_t b1, uint8_t b2,
                             uint8_t *x1, uint8_t *x2)
{
    if (x1 == NULL || x2 == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_gf8_init();

    /* det = a11 * a22 ^ a12 * a21 */
    uint8_t term1 = bf_gf8_mul(a11, a22);
    uint8_t term2 = bf_gf8_mul(a12, a21);
    uint8_t det = bf_gf8_add(term1, term2);

    if (det == 0) {
        return BF_ERR_CORRUPT; /* Singular matrix */
    }

    uint8_t det_inv = bf_gf8_inv(det);

    /* x1 = (b1 * a22 ^ a12 * b2) / det */
    uint8_t num1 = bf_gf8_add(bf_gf8_mul(b1, a22), bf_gf8_mul(a12, b2));
    *x1 = bf_gf8_mul(num1, det_inv);

    /* x2 = (a11 * b2 ^ b1 * a21) / det */
    uint8_t num2 = bf_gf8_add(bf_gf8_mul(a11, b2), bf_gf8_mul(b1, a21));
    *x2 = bf_gf8_mul(num2, det_inv);

    return BF_STATUS_OK;
}

/* ========================================================================== */
/* RAID-6 Syndromic Calculation & Dual Recovery                               */
/* ========================================================================== */

void bf_raid6_calc_syndromes(const uint8_t *const *data_ptrs,
                             size_t num_data,
                             size_t block_size,
                             uint8_t *p_syndrome,
                             uint8_t *q_syndrome)
{
    bf_gf8_init();

    if (p_syndrome != NULL) {
        memset(p_syndrome, 0, block_size);
    }
    if (q_syndrome != NULL) {
        memset(q_syndrome, 0, block_size);
    }

    for (size_t i = 0; i < num_data; i++) {
        const uint8_t *data = data_ptrs[i];
        if (p_syndrome != NULL) {
            bf_gf8_vec_mul_add(p_syndrome, data, 1, block_size);
        }
        if (q_syndrome != NULL) {
            uint8_t coeff = s_gf_exp[i];
            bf_gf8_vec_mul_add(q_syndrome, data, coeff, block_size);
        }
    }
}

bf_status_t bf_raid6_recover_two(const uint8_t *const *surviving_ptrs,
                                 const size_t *surviving_indices,
                                 size_t num_surviving,
                                 size_t failed_idx1,
                                 size_t failed_idx2,
                                 size_t num_data,
                                 size_t block_size,
                                 uint8_t *out_recovered1,
                                 uint8_t *out_recovered2)
{
    if (surviving_ptrs == NULL || surviving_indices == NULL ||
        out_recovered1 == NULL || out_recovered2 == NULL) {
        return BF_ERR_INVALID_ARG;
    }

    bf_gf8_init();

    size_t p_idx = num_data;
    size_t q_idx = num_data + 1;

    /* Ensure failed_idx1 < failed_idx2 */
    if (failed_idx1 > failed_idx2) {
        size_t tmp_i = failed_idx1;
        failed_idx1 = failed_idx2;
        failed_idx2 = tmp_i;
        uint8_t *tmp_p = out_recovered1;
        out_recovered1 = out_recovered2;
        out_recovered2 = tmp_p;
    }

    /* Identify available buffers */
    const uint8_t *p_buf = NULL;
    const uint8_t *q_buf = NULL;
    const uint8_t *surv_data[BF_RAID_MAX_DISKS];
    size_t surv_data_indices[BF_RAID_MAX_DISKS];
    size_t num_surv_data = 0;

    for (size_t i = 0; i < num_surviving; i++) {
        size_t disk_i = surviving_indices[i];
        if (disk_i == p_idx) {
            p_buf = surviving_ptrs[i];
        } else if (disk_i == q_idx) {
            q_buf = surviving_ptrs[i];
        } else if (disk_i < num_data) {
            surv_data[num_surv_data] = surviving_ptrs[i];
            surv_data_indices[num_surv_data] = disk_i;
            num_surv_data++;
        }
    }

    /* Case A: Both P and Q failed (all data disks survive) */
    if (failed_idx1 == p_idx && failed_idx2 == q_idx) {
        bf_raid6_calc_syndromes(surv_data, num_data, block_size, out_recovered1, out_recovered2);
        return BF_STATUS_OK;
    }

    /* Case B: Q and one data disk Dx failed (P survives) */
    if (failed_idx2 == q_idx && failed_idx1 < num_data && p_buf != NULL) {
        /* Dx = P ^ sum(surviving data) */
        memcpy(out_recovered1, p_buf, block_size);
        for (size_t i = 0; i < num_surv_data; i++) {
            bf_gf8_vec_mul_add(out_recovered1, surv_data[i], 1, block_size);
        }

        /* Q is recomputed from all data disks */
        memset(out_recovered2, 0, block_size);
        for (size_t i = 0; i < num_surv_data; i++) {
            uint8_t coeff = s_gf_exp[surv_data_indices[i]];
            bf_gf8_vec_mul_add(out_recovered2, surv_data[i], coeff, block_size);
        }
        uint8_t failed_c = s_gf_exp[failed_idx1];
        bf_gf8_vec_mul_add(out_recovered2, out_recovered1, failed_c, block_size);
        return BF_STATUS_OK;
    }

    /* Case C: P and one data disk Dx failed (Q survives) */
    if (failed_idx1 < num_data && failed_idx2 == p_idx && q_buf != NULL) {
        /* gx * Dx = Q ^ sum(gi * Di for surviving data) */
        uint8_t *q_prime = (uint8_t *)malloc(block_size);
        if (q_prime == NULL) {
            return BF_ERR_NO_MEM;
        }
        memcpy(q_prime, q_buf, block_size);
        for (size_t i = 0; i < num_surv_data; i++) {
            uint8_t coeff = s_gf_exp[surv_data_indices[i]];
            bf_gf8_vec_mul_add(q_prime, surv_data[i], coeff, block_size);
        }

        uint8_t gx = s_gf_exp[failed_idx1];
        uint8_t gx_inv = bf_gf8_inv(gx);
        bf_gf8_vec_mul(out_recovered1, q_prime, gx_inv, block_size);
        free(q_prime);

        /* P is recomputed: sum(all data) */
        memset(out_recovered2, 0, block_size);
        for (size_t i = 0; i < num_surv_data; i++) {
            bf_gf8_vec_mul_add(out_recovered2, surv_data[i], 1, block_size);
        }
        bf_gf8_vec_mul_add(out_recovered2, out_recovered1, 1, block_size);
        return BF_STATUS_OK;
    }

    /* Case D: Two data disks Dx and Dy failed (both P and Q survive) */
    if (failed_idx1 < num_data && failed_idx2 < num_data && p_buf != NULL && q_buf != NULL) {
        size_t x = failed_idx1;
        size_t y = failed_idx2;
        uint8_t gx = s_gf_exp[x];
        uint8_t gy = s_gf_exp[y];

        /* P_surv = sum(surviving data) */
        /* Q_surv = sum(gi * Di for surviving data) */
        uint8_t *p_prime = (uint8_t *)malloc(block_size);
        uint8_t *q_prime = (uint8_t *)malloc(block_size);
        if (p_prime == NULL || q_prime == NULL) {
            free(p_prime);
            free(q_prime);
            return BF_ERR_NO_MEM;
        }

        memcpy(p_prime, p_buf, block_size);
        memcpy(q_prime, q_buf, block_size);

        for (size_t i = 0; i < num_surv_data; i++) {
            bf_gf8_vec_mul_add(p_prime, surv_data[i], 1, block_size);
            uint8_t coeff = s_gf_exp[surv_data_indices[i]];
            bf_gf8_vec_mul_add(q_prime, surv_data[i], coeff, block_size);
        }

        /*
         * Dx ^ Dy = P'
         * gx * Dx ^ gy * Dy = Q'
         *
         * Multiply first eq by gy: gy * Dx ^ gy * Dy = gy * P'
         * Add to second: (gx ^ gy) * Dx = gy * P' ^ Q'
         * Dx = (gy * P' ^ Q') / (gx ^ gy)
         * Dy = P' ^ Dx
         */
        uint8_t denom = bf_gf8_add(gx, gy);
        uint8_t denom_inv = bf_gf8_inv(denom);

        for (size_t b = 0; b < block_size; b++) {
            uint8_t pp = p_prime[b];
            uint8_t qp = q_prime[b];

            uint8_t num = bf_gf8_add(bf_gf8_mul(gy, pp), qp);
            uint8_t dx = bf_gf8_mul(num, denom_inv);
            uint8_t dy = bf_gf8_add(pp, dx);

            out_recovered1[b] = dx;
            out_recovered2[b] = dy;
        }

        free(p_prime);
        free(q_prime);
        return BF_STATUS_OK;
    }

    return BF_ERR_UNSUPPORTED;
}
