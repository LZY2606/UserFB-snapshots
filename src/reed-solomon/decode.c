#include "correct/reed-solomon/encode.h"

// Fast GF(2^8) multiplication through the per-instance lookup table built in
// correct_reed_solomon_create. The table contains exactly the same products as
// the exp/log helpers in field.h, so results are bit-identical.
static inline field_element_t rs_gf_mul(const correct_reed_solomon *rs,
                                        field_element_t l, field_element_t r) {
    return rs->mul_table[(unsigned int)l * 256u + (unsigned int)r];
}

// Truncated polynomial product res = l * r, keeping degrees up to res->order
// (the same modulo-x^n semantics as polynomial_mul with a bounded result),
// using the fast multiplication table. The result coefficients are zeroed.
static void rs_poly_mul_trunc(const correct_reed_solomon *rs,
                              const polynomial_t *l, const polynomial_t *r,
                              polynomial_t *res) {
    memset(res->coeff, 0, (res->order + 1) * sizeof(field_element_t));
    for (unsigned int i = 0; i <= l->order; i++) {
        if (i > res->order) {
            continue;
        }
        unsigned int j_limit = (r->order > res->order - i)
                                   ? res->order - i
                                   : r->order;
        for (unsigned int j = 0; j <= j_limit; j++) {
            res->coeff[i + j] ^= rs_gf_mul(rs, l->coeff[i], r->coeff[j]);
        }
    }
}

// Berlekamp-Massey algorithm to find the LFSR that describes the (possibly
// modified) syndrome sequence. Returns the locator order and writes the error
// locator polynomial to rs->error_locator.
//
// This is the original libcorrect BM implementation, kept in its arithmetic so
// that every in-capability frame decodes to the exact same payload as before.
// Every buffer it touches is sized for num_roots and the loop bound is
// num_roots - num_erasures, so indices stay in bounds.
static unsigned int reed_solomon_find_error_locator(correct_reed_solomon *rs,
                                                    size_t num_erasures) {
    unsigned int numerrors = 0;

    memset(rs->error_locator.coeff, 0, (rs->min_distance + 1) * sizeof(field_element_t));

    // initialize to f(x) = 1
    rs->error_locator.coeff[0] = 1;
    rs->error_locator.order = 0;

    memcpy(rs->last_error_locator.coeff, rs->error_locator.coeff,
           (rs->min_distance + 1) * sizeof(field_element_t));
    rs->last_error_locator.order = rs->error_locator.order;

    field_element_t discrepancy;
    field_element_t last_discrepancy = 1;
    unsigned int delay_length = 1;

    for (unsigned int i = rs->error_locator.order;
         i < rs->min_distance - num_erasures; i++) {
        discrepancy = rs->syndromes[i];
        for (unsigned int j = 1; j <= numerrors; j++) {
            discrepancy = field_add(rs->field, discrepancy,
                                    rs_gf_mul(rs, rs->error_locator.coeff[j],
                                              rs->syndromes[i - j]));
        }

        if (!discrepancy) {
            // our existing LFSR describes the new syndrome as well
            // leave it as-is but update the number of delay elements
            //   so that if a discrepancy occurs later we can eliminate it
            delay_length++;
            continue;
        }

        if (2 * numerrors <= i) {
            // there's a discrepancy, but we still have room for more taps
            // lengthen LFSR by one tap and set weight to eliminate discrepancy

            // shift the last locator by the delay length, multiply by discrepancy,
            //   and divide by the last discrepancy
            // we move down because we're shifting up, and this prevents overwriting
            for (int j = rs->last_error_locator.order; j >= 0; j--) {
                // the bounds here will be ok since we have a headroom of numerrors
                rs->last_error_locator.coeff[j + delay_length] = field_div(
                    rs->field,
                    rs_gf_mul(rs, rs->last_error_locator.coeff[j], discrepancy),
                    last_discrepancy);
            }
            for (int j = delay_length - 1; j >= 0; j--) {
                rs->last_error_locator.coeff[j] = 0;
            }

            // locator = locator - last_locator
            // we will also update last_locator to be locator before this loop takes place
            field_element_t temp;
            for (int j = 0; j <= (rs->last_error_locator.order + delay_length); j++) {
                temp = rs->error_locator.coeff[j];
                rs->error_locator.coeff[j] =
                    field_add(rs->field, rs->error_locator.coeff[j], rs->last_error_locator.coeff[j]);
                rs->last_error_locator.coeff[j] = temp;
            }
            unsigned int temp_order = rs->error_locator.order;
            rs->error_locator.order = rs->last_error_locator.order + delay_length;
            rs->last_error_locator.order = temp_order;

            // now last_locator is locator before we started,
            //   and locator is (locator - (discrepancy/last_discrepancy) * x^(delay_length) * last_locator)

            numerrors = i + 1 - numerrors;
            last_discrepancy = discrepancy;
            delay_length = 1;
            continue;
        }

        // no more taps
        // unlike the previous case, we are preserving last locator,
        //    but we'll update locator as before
        // we're basically flattening the two loops from the previous case because
        //    we no longer need to update last_locator
        for (int j = rs->last_error_locator.order; j >= 0; j--) {
            rs->error_locator.coeff[j + delay_length] =
                field_add(rs->field, rs->error_locator.coeff[j + delay_length],
                          field_div(rs->field,
                                    rs_gf_mul(rs, rs->last_error_locator.coeff[j],
                                              discrepancy),
                                    last_discrepancy));
        }
        rs->error_locator.order = (rs->last_error_locator.order + delay_length > rs->error_locator.order)
                                      ? rs->last_error_locator.order + delay_length
                                      : rs->error_locator.order;
        delay_length++;
    }
    return rs->error_locator.order;
}

void correct_reed_solomon_decoder_create(correct_reed_solomon *rs) {
    size_t r = rs->min_distance;
    rs->has_init_decode = true;
    rs->syndromes = calloc(r, sizeof(field_element_t));
    rs->modified_syndromes = calloc(2 * r, sizeof(field_element_t));
    rs->received_polynomial = polynomial_create(rs->block_length - 1);
    rs->error_locator = polynomial_create(r);
    rs->error_locator_log = polynomial_create(r);
    rs->erasure_locator = polynomial_create(r);
    rs->error_roots = calloc(2 * r, sizeof(field_element_t));
    rs->error_vals = malloc(r * sizeof(field_element_t));
    rs->error_locations = malloc(r * sizeof(field_logarithm_t));

    rs->last_error_locator = polynomial_create(r);
    rs->error_evaluator = polynomial_create(r - 1);
    rs->error_locator_derivative = polynomial_create(r - 1);

    rs->init_from_roots_scratch[0] = polynomial_create(r);
    rs->init_from_roots_scratch[1] = polynomial_create(r);
}

// Validate the caller-supplied erasure table. Every entry must be a distinct
// index inside the received frame, and the number of erasures must not exceed
// the number of parity roots. Returns 0 on success, -1 otherwise. `seen` is a
// caller-provided 256-byte bitmap marked with the valid erasure positions and
// used later by the radius gate.
static int reed_solomon_validate_erasures(size_t encoded_length, size_t num_roots,
                                          const uint8_t *erasure_locations,
                                          size_t erasure_length, uint8_t *seen) {
    memset(seen, 0, 256);
    if (erasure_length > num_roots) {
        return -1;
    }
    if (erasure_length == 0) {
        return 0;
    }
    if (!erasure_locations) {
        return -1;
    }
    for (size_t i = 0; i < erasure_length; i++) {
        uint8_t position = erasure_locations[i];
        if ((size_t)position >= encoded_length) {
            return -1;
        }
        if (seen[position]) {
            return -1;
        }
        seen[position] = 1;
    }
    return 0;
}

// Shared decode implementation for both the plain and erasure entry points.
// Returns the number of payload bytes written to msg (encoded_length - roots)
// or -1 if the frame is invalid or cannot be brought back inside the code's
// correction radius.
static ssize_t reed_solomon_decode_core(correct_reed_solomon *rs,
                                        const uint8_t *encoded, size_t encoded_length,
                                        const uint8_t *erasure_locations,
                                        size_t erasure_length, uint8_t *msg) {
    if (!rs || !encoded || !msg) {
        return -1;
    }

    const size_t r = rs->min_distance;
    const size_t block_length = rs->block_length;

    // A frame longer than the 255-symbol block cannot be a legal RS block,
    // and a frame shorter than the root count has no payload at all (the old
    // code underflowed msg_length here and wrote far past the output buffer).
    if (encoded_length > block_length || encoded_length < r) {
        return -1;
    }

    uint8_t erasure_seen[256] = {0};
    if (reed_solomon_validate_erasures(encoded_length, r, erasure_locations,
                                        erasure_length, erasure_seen) != 0) {
        return -1;
    }

    const size_t L = encoded_length;
    const size_t msg_length = L - r;
    const size_t e = erasure_length;

    if (!rs->has_init_decode) {
        correct_reed_solomon_decoder_create(rs);
    }

    // The wire format stores the payload first and the parity last, while the
    // polynomial coordinate system is low-degree-first: wire byte w is the
    // coefficient of x^(L-1-w). Copy and zero-pad the virtual shortened block
    // (the missing high-degree symbols are implicit zeros).
    memset(rs->received_polynomial.coeff, 0,
           block_length * sizeof(field_element_t));
    for (size_t w = 0; w < L; w++) {
        rs->received_polynomial.coeff[L - 1 - w] = encoded[w];
    }

    // Syndromes. With the coordinate reversal above, evaluating the received
    // polynomial at root_i is a Horner run over the wire bytes in transmission
    // order. All r Horner chains are interleaved byte-by-byte: each chain has
    // a carried dependency on its own previous accumulator, but the r chains
    // are independent of one another, so the out-of-order core overlaps the
    // table-load latencies instead of stalling on one serial chain. This is
    // algebraically identical to the old LUT evaluation over all 255
    // coefficients but only touches the L bytes actually present.
    uint8_t syndrome_eval[256];
    for (size_t i = 0; i < r; i++) {
        syndrome_eval[i] = 0;
    }
    for (size_t w = 0; w < L; w++) {
        const field_element_t byte = encoded[w];
        for (size_t i = 0; i < r; i++) {
            syndrome_eval[i] =
                rs_gf_mul(rs, syndrome_eval[i], rs->generator_roots[i]) ^ byte;
        }
    }
    for (size_t i = 0; i < r; i++) {
        rs->syndromes[i] = syndrome_eval[i];
    }

    bool all_zero = true;
    for (size_t i = 0; i < r; i++) {
        if (rs->syndromes[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) {
        // No error in the received block; the message region is already correct.
        for (size_t i = 0; i < msg_length; i++) {
            msg[i] = rs->received_polynomial.coeff[L - 1 - i];
        }
        return (ssize_t)msg_length;
    }

    uint8_t original_syndromes[256];
    unsigned int bm_order;

    if (e > 0) {
        // Map each declared wire index to its polynomial coefficient position
        // p = L-1-w and to the reciprocal locator root rho = alpha^(-gap*p).
        for (size_t i = 0; i < e; i++) {
            const size_t w = (size_t)erasure_locations[i];
            const size_t p = L - 1 - w;
            rs->error_locations[i] = (field_logarithm_t)p;
            const unsigned int power_index =
                (unsigned int)(((unsigned int)rs->generator_root_gap * p) % 255u);
            const unsigned int inverse_index =
                (power_index == 0) ? 0u : 255u - power_index;
            rs->error_roots[i] = rs->field.exp[inverse_index];
        }

        // Expand the erasure roots into the erasure locator polynomial.
        rs->erasure_locator = polynomial_init_from_roots(
            rs->field, (unsigned int)e, rs->error_roots, rs->erasure_locator,
            rs->init_from_roots_scratch);

        // Modified syndromes = erasure_locator * syndrome_poly, truncated to
        // degree r-1 (the multiplication helper stops at res.order).
        polynomial_t syndrome_poly;
        syndrome_poly.order = (unsigned int)r - 1;
        syndrome_poly.coeff = rs->syndromes;
        polynomial_t modified_poly;
        modified_poly.order = (unsigned int)r - 1;
        modified_poly.coeff = rs->modified_syndromes;
        rs_poly_mul_trunc(rs, &rs->erasure_locator, &syndrome_poly,
                          &modified_poly);

        // Forney needs the original syndromes later; keep them on the stack
        // instead of a per-call heap allocation.
        memcpy(original_syndromes, rs->syndromes, r * sizeof(field_element_t));

        // The BM run consumes the high r-e coefficients of the product.
        for (size_t k = 0; k < r - e; k++) {
            rs->syndromes[k] = rs->modified_syndromes[e + k];
        }

        bm_order = reed_solomon_find_error_locator(rs, e);
        rs->error_locator.order = bm_order;
        if (e + (size_t)bm_order > r) {
            return -1;
        }
    } else {
        bm_order = reed_solomon_find_error_locator(rs, 0);
        rs->error_locator.order = bm_order;
        if ((size_t)bm_order > r) {
            return -1;
        }
    }

    // Chien-style root search restricted to positions that actually exist in
    // this frame. Candidate roots are rho_p = alpha^(-gap*p), p = 0..L-1, and
    // gap is coprime to 255 (checked at create time) so each in-frame position
    // maps to a distinct root and the position comes back directly.
    //
    // All candidate evaluations are run as one transposed Horner pass: the
    // locator coefficients are streamed from highest degree to lowest and every
    // candidate accumulator is updated with its own rho_p. This keeps the
    // multiply count at L*(order+1) while the independent candidate chains
    // overlap their table-load latencies. Roots that would map into the virtual
    // zero padding (p >= L) are not enumerated; if the locator degree is not
    // fully matched inside the frame the pattern is beyond what this shortened
    // block can account for.
    const unsigned int loc_order = (unsigned int)bm_order;
    field_element_t chien_rho[256];
    field_element_t chien_acc[256];
    for (size_t p = 0; p < L; p++) {
        const unsigned int power_index =
            (unsigned int)(((unsigned int)rs->generator_root_gap * p) % 255u);
        const unsigned int inverse_index = (power_index == 0) ? 0u : 255u - power_index;
        chien_rho[p] = rs->field.exp[inverse_index];
        chien_acc[p] = 0;
    }
    for (int k = (int)loc_order; k >= 0; k--) {
        const field_element_t coefficient = rs->error_locator.coeff[k];
        for (size_t p = 0; p < L; p++) {
            chien_acc[p] = rs_gf_mul(rs, chien_acc[p], chien_rho[p]) ^ coefficient;
        }
    }
    unsigned int found = 0;
    for (size_t p = 0; p < L; p++) {
        if (chien_acc[p] == 0) {
            rs->error_roots[e + found] = chien_rho[p];
            rs->error_locations[e + found] = (field_logarithm_t)p;
            found++;
        }
    }
    if (found != bm_order) {
        // The locator does not have exactly as many in-frame roots as its
        // degree: too many errors, repeated roots, or a degenerate syndrome.
        return -1;
    }

    const size_t total_errors = e + (size_t)found;
    if (total_errors == 0 || total_errors > r) {
        return -1;
    }

    // The full locator is the product of the erasure locator and the BM
    // locator (or just the BM locator when there are no erasures).
    polynomial_t *full_locator;
    if (e == 0) {
        full_locator = &rs->error_locator;
    } else {
        rs->last_error_locator.order = (unsigned int)total_errors;
        rs_poly_mul_trunc(rs, &rs->erasure_locator, &rs->error_locator,
                           &rs->last_error_locator);
        full_locator = &rs->last_error_locator;
    }

    // Error evaluator omega(x) = S(x) * Lambda(x) mod x^r.
    polynomial_t evaluator_syndromes;
    evaluator_syndromes.order = (unsigned int)r - 1;
    evaluator_syndromes.coeff = (e > 0) ? original_syndromes : rs->syndromes;
    rs->error_evaluator.order = (unsigned int)r - 1;
    rs_poly_mul_trunc(rs, full_locator, &evaluator_syndromes,
                      &rs->error_evaluator);

    // Formal derivative Lambda'(x).
    rs->error_locator_derivative.order = (unsigned int)total_errors - 1;
    polynomial_formal_derivative(rs->field, *full_locator,
                                 rs->error_locator_derivative);

    // Forney algorithm: e(j) = X(j)^(1-c) * omega(rho_j) / Lambda'(rho_j),
    // with c = first_consecutive_root and rho_j the locator root. Evaluate
    // omega and the derivative at every root with interleaved Horner chains so
    // the per-root dependency latency is overlapped.
    field_element_t omega_at[256];
    field_element_t derivative_at[256];
    for (size_t i = 0; i < total_errors; i++) {
        omega_at[i] = 0;
        derivative_at[i] = 0;
    }
    for (int k = (int)r - 1; k >= 0; k--) {
        const field_element_t coefficient = rs->error_evaluator.coeff[k];
        for (size_t i = 0; i < total_errors; i++) {
            omega_at[i] = rs_gf_mul(rs, omega_at[i], rs->error_roots[i]) ^ coefficient;
        }
    }
    const unsigned int derivative_order = (unsigned int)total_errors - 1;
    for (int k = (int)derivative_order; k >= 0; k--) {
        const field_element_t coefficient = rs->error_locator_derivative.coeff[k];
        for (size_t i = 0; i < total_errors; i++) {
            derivative_at[i] =
                rs_gf_mul(rs, derivative_at[i], rs->error_roots[i]) ^ coefficient;
        }
    }
    for (size_t i = 0; i < total_errors; i++) {
        const field_element_t rho = rs->error_roots[i];
        if (rho == 0) {
            rs->error_vals[i] = 0;
            continue;
        }
        const int forney_power = (int)rs->first_consecutive_root - 1;
        const field_element_t root_factor = field_pow(rs->field, rho, forney_power);
        const field_element_t quotient = field_div(rs->field, omega_at[i],
                                                   derivative_at[i]);
        rs->error_vals[i] = rs_gf_mul(rs, root_factor, quotient);
    }

    // Apply the corrections to the received polynomial. Every location is a
    // validated in-frame coefficient index.
    for (size_t i = 0; i < total_errors; i++) {
        const size_t p = (size_t)rs->error_locations[i];
        if (p >= block_length) {
            return -1;
        }
        rs->received_polynomial.coeff[p] =
            field_sub(rs->field, rs->received_polynomial.coeff[p],
                      rs->error_vals[i]);
    }

    // Post-decode radius gate. Reconstruct the corrected wire frame and compare
    // it against what was received. The payload is only accepted if its own
    // codeword stays inside the correction radius of this root count:
    //   * every differing symbol (erasure positions included) must not exceed r;
    //   * the erasure/error budget e + 2*u (u = mismatches at positions the
    //     demodulator did not flag) must not exceed r.
    // This guarantees that no result outside the code's correction radius can
    // ever be reported as success, even for pathological input.
    uint8_t corrected_wire[256];
    size_t diff_all = 0;
    size_t diff_unflagged = 0;
    for (size_t w = 0; w < L; w++) {
        corrected_wire[w] = rs->received_polynomial.coeff[L - 1 - w];
        if (corrected_wire[w] != encoded[w]) {
            diff_all++;
            if (!erasure_seen[w]) {
                diff_unflagged++;
            }
        }
    }
    if (diff_all > r || e + 2 * diff_unflagged > r) {
        return -1;
    }

    // The candidate is verified; hand back the message region.
    for (size_t i = 0; i < msg_length; i++) {
        msg[i] = rs->received_polynomial.coeff[L - 1 - i];
    }
    return (ssize_t)msg_length;
}

ssize_t correct_reed_solomon_decode(correct_reed_solomon *rs, const uint8_t *encoded,
                                    size_t encoded_length, uint8_t *msg) {
    return reed_solomon_decode_core(rs, encoded, encoded_length, NULL, 0, msg);
}

ssize_t correct_reed_solomon_decode_with_erasures(correct_reed_solomon *rs,
                                                  const uint8_t *encoded,
                                                  size_t encoded_length,
                                                  const uint8_t *erasure_locations,
                                                  size_t erasure_length, uint8_t *msg) {
    return reed_solomon_decode_core(rs, encoded, encoded_length, erasure_locations,
                                    erasure_length, msg);
}
