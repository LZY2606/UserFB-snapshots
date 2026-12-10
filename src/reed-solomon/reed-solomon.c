#include "correct/reed-solomon/reed-solomon.h"

// coeff must be of size nroots + 1
// e.g. 2 roots (x + alpha)(x + alpha^2) yields a poly with 3 terms x^2 + g0*x + g1
static polynomial_t reed_solomon_build_generator(field_t field, unsigned int nroots, field_element_t first_consecutive_root, unsigned int root_gap, polynomial_t generator, field_element_t *roots) {
    // generator has order 2*t
    // of form (x + alpha^1)(x + alpha^2)...(x - alpha^2*t)
    for (unsigned int i = 0; i < nroots; i++) {
        roots[i] = field.exp[(root_gap * (i + first_consecutive_root)) % 255];
    }
    return polynomial_create_from_roots(field, nroots, roots);
}

// Validate that primitive_polynomial is an 8-degree primitive polynomial of
// GF(2^8): it must have the x^8 term and no higher terms, and the field
// generator x (the byte 0x02 in the exp table) must have multiplicative order
// exactly 255. The latter also implies irreducibility.
static bool reed_solomon_primitive_polynomial_valid(field_operation_t primitive_polynomial) {
    if (primitive_polynomial < 0x100 || primitive_polynomial > 0x1ff) {
        return false;
    }

    field_t field = field_create(primitive_polynomial);
    bool primitive = (field.exp[255] == 1);
    if (primitive) {
        for (unsigned int i = 1; i < 255; i++) {
            if (field.exp[i] == 1) {
                // x returned to 1 before its full 255-step cycle
                primitive = false;
                break;
            }
        }
    }
    field_destroy(field);
    return primitive;
}

// gcd(gap, 255) must be 1 so that the generator roots stay distinct and the
// coordinate mapping between wire positions and root powers is invertible.
static bool reed_solomon_root_gap_valid(unsigned int gap) {
    if (gap == 0 || gap >= 255) {
        return false;
    }
    unsigned int a = gap;
    unsigned int b = 255;
    while (b != 0) {
        unsigned int r = a % b;
        a = b;
        b = r;
    }
    return a == 1;
}

correct_reed_solomon *correct_reed_solomon_create(uint16_t primitive_polynomial,
                                                  uint8_t first_consecutive_root,
                                                  uint8_t generator_root_gap,
                                                  size_t num_roots) {
    // The code is an 8-bit-symbol Reed-Solomon code with at most 254 parity
    // roots (a (255, 255-num_roots) code). Zero roots has no meaning and
    // 255 roots leaves no message symbols; both must be rejected before any
    // allocation or arithmetic happens.
    if (num_roots == 0 || num_roots >= 255) {
        return NULL;
    }
    if (!reed_solomon_root_gap_valid(generator_root_gap)) {
        return NULL;
    }
    if (!reed_solomon_primitive_polynomial_valid((field_operation_t)primitive_polynomial)) {
        return NULL;
    }

    correct_reed_solomon *rs = calloc(1, sizeof(correct_reed_solomon));
    if (!rs) {
        return NULL;
    }
    rs->field = field_create((field_operation_t)primitive_polynomial);

    rs->block_length = 255;
    rs->min_distance = num_roots;
    rs->message_length = rs->block_length - rs->min_distance;

    rs->first_consecutive_root = (field_logarithm_t)first_consecutive_root;
    rs->generator_root_gap = (field_logarithm_t)generator_root_gap;

    rs->generator_roots = malloc(rs->min_distance * sizeof(field_element_t));
    rs->mul_table = malloc(256u * 256u * sizeof(field_element_t));
    if (!rs->generator_roots || !rs->mul_table) {
        free(rs->generator_roots);
        free(rs->mul_table);
        field_destroy(rs->field);
        free(rs);
        return NULL;
    }

    // Build the direct multiplication table used by the decode hot loops.
    for (unsigned int a = 0; a < 256; a++) {
        for (unsigned int b = 0; b < 256; b++) {
            rs->mul_table[a * 256u + b] =
                field_mul(rs->field, (field_element_t)a, (field_element_t)b);
        }
    }

    rs->generator = reed_solomon_build_generator(rs->field, (unsigned int)rs->min_distance,
                                                 rs->first_consecutive_root,
                                                 (unsigned int)rs->generator_root_gap,
                                                 rs->generator, rs->generator_roots);

    rs->encoded_polynomial = polynomial_create(rs->block_length - 1);
    rs->encoded_remainder = polynomial_create(rs->block_length - 1);
    if (!rs->generator.coeff || !rs->encoded_polynomial.coeff ||
        !rs->encoded_remainder.coeff) {
        polynomial_destroy(rs->generator);
        polynomial_destroy(rs->encoded_polynomial);
        polynomial_destroy(rs->encoded_remainder);
        free(rs->generator_roots);
        free(rs->mul_table);
        field_destroy(rs->field);
        free(rs);
        return NULL;
    }

    rs->has_init_decode = false;

    return rs;
}

void correct_reed_solomon_destroy(correct_reed_solomon *rs) {
    if (!rs) {
        return;
    }
    field_destroy(rs->field);
    polynomial_destroy(rs->generator);
    free(rs->generator_roots);
    polynomial_destroy(rs->encoded_polynomial);
    polynomial_destroy(rs->encoded_remainder);
    free(rs->mul_table);
    if (rs->has_init_decode) {
        free(rs->syndromes);
        free(rs->modified_syndromes);
        polynomial_destroy(rs->received_polynomial);
        polynomial_destroy(rs->error_locator);
        polynomial_destroy(rs->error_locator_log);
        polynomial_destroy(rs->erasure_locator);
        free(rs->error_roots);
        free(rs->error_vals);
        free(rs->error_locations);
        polynomial_destroy(rs->last_error_locator);
        polynomial_destroy(rs->error_evaluator);
        polynomial_destroy(rs->error_locator_derivative);
        polynomial_destroy(rs->init_from_roots_scratch[0]);
        polynomial_destroy(rs->init_from_roots_scratch[1]);
    }
    free(rs);
}

void correct_reed_solomon_debug_print(correct_reed_solomon *rs) {
    for (unsigned int i = 0; i < 256; i++) {
        printf("%3d  %3d    %3d  %3d\n", i, rs->field.exp[i], i, rs->field.log[i]);
    }
    printf("\n");

    printf("roots: ");
    for (unsigned int i = 0; i < rs->min_distance; i++) {
        printf("%d", rs->generator_roots[i]);
        if (i < rs->min_distance - 1) {
            printf(", ");
        }
    }
    printf("\n\n");

    printf("generator: ");
    for (unsigned int i = rs->generator.order + 1; i > 0; i--) {
        printf("%d*x^%d", rs->generator.coeff[i - 1], i - 1);
        if (i > 1) {
            printf(" + ");
        }
    }
    printf("\n\n");

    printf("generator (alpha format): ");
    for (unsigned int i = rs->generator.order + 1; i > 0; i--) {
        printf("alpha^%d*x^%d", rs->field.log[rs->generator.coeff[i - 1]], i - 1);
        if (i > 1) {
            printf(" + ");
        }
    }
    printf("\n\n");

    printf("remainder: ");
    bool has_printed = false;
    for (unsigned int i = 0; i < rs->encoded_remainder.order + 1; i++) {
        if (!rs->encoded_remainder.coeff[i]) {
            continue;
        }
        if (has_printed) {
            printf(" + ");
        }
        has_printed = true;
        printf("%d*x^%d", rs->encoded_remainder.coeff[i], i);
    }
    printf("\n\n");

    printf("syndromes: ");
    for (unsigned int i = 0; i < rs->min_distance; i++) {
        printf("%d", rs->syndromes[i]);
        if (i < rs->min_distance - 1) {
            printf(", ");
        }
    }
    printf("\n\n");

    printf("numerrors: %d\n\n", rs->error_locator.order);

    printf("error locator: ");
    has_printed = false;
    for (unsigned int i = 0; i <= rs->error_locator.order; i++) {
        if (!rs->error_locator.coeff[i]) {
            continue;
        }
        if (has_printed) {
            printf(" + ");
        }
        has_printed = true;
        printf("%d*x^%d", rs->error_locator.coeff[i], i);
    }
    printf("\n\n");

    printf("error roots: ");
    for (unsigned int i = 0; i < rs->error_locator.order; i++) {
        printf("%d@%d", polynomial_eval(rs->field, rs->error_locator, rs->error_roots[i]), rs->error_roots[i]);
        if (i < rs->error_locator.order - 1) {
            printf(", ");
        }
    }
    printf("\n\n");

    printf("error evaluator: ");
    has_printed = false;
    for (unsigned int i = 0; i < rs->error_evaluator.order; i++) {
        if (!rs->error_evaluator.coeff[i]) {
            continue;
        }
        if (has_printed) {
            printf(" + ");
        }
        has_printed = true;
        printf("%d*x^%d", rs->error_evaluator.coeff[i], i);
    }
    printf("\n\n");

    printf("error locator derivative: ");
    has_printed = false;
    for (unsigned int i = 0; i < rs->error_locator_derivative.order; i++) {
        if (!rs->error_locator_derivative.coeff[i]) {
            continue;
        }
        if (has_printed) {
            printf(" + ");
        }
        has_printed = true;
        printf("%d*x^%d", rs->error_locator_derivative.coeff[i], i);
    }
    printf("\n\n");

    printf("error locator: ");
    for (unsigned int i = 0; i < rs->error_locator.order; i++) {
        printf("%d@%d", rs->error_vals[i], rs->error_locations[i]);
        if (i < rs->error_locator.order - 1) {
            printf(", ");
        }
    }
    printf("\n\n");
}
