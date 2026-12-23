/*
 * FactHash C port of the maintained Python 3 implementation.
 * Copyright 2011-2026 Bobby Kramer
 * Licensed under the Apache License, Version 2.0; see LICENSE and NOTICE.
 *
 * Build the library together with FactHash_Tests.c or test.c.  Integers use
 * little-endian uint32 limbs (no external bigint library).
 */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#include "FactHash.h"

/* Default block size, in bytes. Python: BLOCK_SIZE_BYTES. */
static const size_t BLOCK_SIZE_BYTES = 256U;

/* 64×64 → 128 multiply-accumulate: *limb = *limb * mul + *carry; *carry = hi. */
static void mac_u64(uint64_t *limb, uint64_t mul, uint64_t *carry)
{
#ifdef _MSC_VER
    uint64_t hi;
    uint64_t lo = _umul128(*limb, mul, &hi);
    uint64_t sum = lo + *carry;
    if (sum < lo) {
        ++hi;
    }
    *limb = sum;
    *carry = hi;
#else
    unsigned __int128 current =
        (unsigned __int128)(*limb) * mul + *carry;
    *limb = (uint64_t)current;
    *carry = (uint64_t)(current >> 64);
#endif
}

/* *out = x*a + y*b + *carry; *carry = hi.  Requires a, b < 2^62. */
static void mac2_u64(uint64_t x, uint64_t a, uint64_t y, uint64_t b,
                     uint64_t *carry, uint64_t *out)
{
#ifdef _MSC_VER
    uint64_t hi1;
    uint64_t hi2;
    uint64_t lo1 = _umul128(x, a, &hi1);
    uint64_t lo2 = _umul128(y, b, &hi2);
    uint64_t lo = lo1 + lo2;
    uint64_t hi = hi1 + hi2 + (lo < lo1);
    uint64_t sum = lo + *carry;
    hi += sum < lo;
    *out = sum;
    *carry = hi;
#else
    unsigned __int128 current = (unsigned __int128)x * a +
                                (unsigned __int128)y * b + *carry;
    *out = (uint64_t)current;
    *carry = (uint64_t)(current >> 64);
#endif
}

/* 128÷64 → quot in *lo_io, rem returned. hi:lo is the dividend. */
static uint64_t div_128_64(uint64_t hi, uint64_t *lo_io, uint64_t divisor)
{
#ifdef _MSC_VER
    uint64_t rem;
    *lo_io = _udiv128(hi, *lo_io, divisor, &rem);
    return rem;
#else
    unsigned __int128 current = ((unsigned __int128)hi << 64) | *lo_io;
    *lo_io = (uint64_t)(current / divisor);
    return (uint64_t)(current % divisor);
#endif
}

enum {
    FACTHASH_OK = 0,
    FACTHASH_INVALID_ARGUMENT = 1,
    FACTHASH_ALLOCATION_FAILURE = 2,
    FACTHASH_INPUT_ERROR = 3
};

typedef struct {
    uint32_t *limbs; /* little-endian 32-bit limbs */
    size_t length;
    size_t capacity;
    int sign; /* -1, 0, +1 */
} BigInt;

typedef struct {
    BigInt *values;
    size_t count; /* number of entries: values[k] == (k+1)! */
    size_t capacity;
    int ready;
} Factorials;

static FILE *open_binary_read(const char *path)
{
#ifdef _MSC_VER
    FILE *file = NULL;
    if (fopen_s(&file, path, "rb") != 0) {
        return NULL;
    }
    return file;
#else
    return fopen(path, "rb");
#endif
}

static void bi_init(BigInt *value)
{
    value->limbs = NULL;
    value->length = 0;
    value->capacity = 0;
    value->sign = 0;
}

static void bi_clear(BigInt *value)
{
    free(value->limbs);
    bi_init(value);
}

static int bi_reserve(BigInt *value, size_t needed)
{
    uint32_t *next;
    size_t capacity;
    if (needed <= value->capacity) {
        return 1;
    }
    capacity = value->capacity ? value->capacity : 4;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2) {
            capacity = needed;
            break;
        }
        capacity *= 2;
    }
    next = (uint32_t *)realloc(value->limbs, capacity * sizeof(*next));
    if (next == NULL) {
        return 0;
    }
    value->limbs = next;
    value->capacity = capacity;
    return 1;
}

static void bi_normalize(BigInt *value)
{
    while (value->length > 0 && value->limbs[value->length - 1] == 0) {
        --value->length;
    }
    if (value->length == 0) {
        value->sign = 0;
    } else if (value->sign == 0) {
        value->sign = 1;
    }
}

static int bi_copy(BigInt *destination, const BigInt *source)
{
    if (!bi_reserve(destination, source->length == 0 ? 1 : source->length)) {
        return 0;
    }
    if (source->length != 0) {
        memcpy(destination->limbs, source->limbs, source->length * sizeof(uint32_t));
    }
    destination->length = source->length;
    destination->sign = source->sign;
    return 1;
}

static int bi_set_u32(BigInt *value, uint32_t number)
{
    if (number == 0) {
        value->length = 0;
        value->sign = 0;
        return 1;
    }
    if (!bi_reserve(value, 1)) {
        return 0;
    }
    value->limbs[0] = number;
    value->length = 1;
    value->sign = 1;
    return 1;
}

static int bi_set_small(BigInt *value, unsigned int number)
{
    return bi_set_u32(value, (uint32_t)number);
}

static int bi_compare_abs(const BigInt *left, const BigInt *right)
{
    size_t i;
    if (left->length != right->length) {
        return left->length < right->length ? -1 : 1;
    }
    for (i = left->length; i > 0; --i) {
        if (left->limbs[i - 1] != right->limbs[i - 1]) {
            return left->limbs[i - 1] < right->limbs[i - 1] ? -1 : 1;
        }
    }
    return 0;
}

/* Magnitude byte length (no sign). */
static size_t bi_nbytes(const BigInt *value)
{
    uint32_t top;
    size_t bytes;
    if (value->length == 0) {
        return 0;
    }
    top = value->limbs[value->length - 1];
    bytes = (value->length - 1) * 4;
    if (top > 0xffffffU) {
        return bytes + 4;
    }
    if (top > 0xffffU) {
        return bytes + 3;
    }
    if (top > 0xffU) {
        return bytes + 2;
    }
    return bytes + 1;
}

static unsigned char bi_get_byte(const BigInt *value, size_t index)
{
    size_t limb = index / 4;
    if (limb >= value->length) {
        return 0;
    }
    return (unsigned char)(value->limbs[limb] >> (8 * (index % 4)));
}

static int bi_add_small(BigInt *value, unsigned int addend)
{
    size_t i = 0;
    uint64_t carry = addend;
    if (value->sign < 0) {
        return 0;
    }
    if (value->sign == 0 && carry != 0) {
        value->sign = 1;
    }
    while (carry != 0) {
        uint64_t sum;
        if (i == value->length) {
            if (!bi_reserve(value, value->length + 1)) {
                return 0;
            }
            value->limbs[value->length++] = 0;
        }
        sum = (uint64_t)value->limbs[i] + carry;
        value->limbs[i] = (uint32_t)sum;
        carry = sum >> 32;
        ++i;
    }
    return 1;
}

static int bi_multiply_small(BigInt *value, unsigned int multiplier)
{
    size_t i;
    uint64_t carry = 0;
    if (multiplier == 0 || value->sign == 0) {
        value->length = 0;
        value->sign = 0;
        return 1;
    }
    for (i = 0; i < value->length; ++i) {
        uint64_t product = (uint64_t)value->limbs[i] * multiplier + carry;
        value->limbs[i] = (uint32_t)product;
        carry = product >> 32;
    }
    if (carry != 0) {
        if (!bi_reserve(value, value->length + 1)) {
            return 0;
        }
        value->limbs[value->length++] = (uint32_t)carry;
    }
    if (value->length != 0 && value->sign == 0) {
        value->sign = 1;
    }
    return 1;
}

static int bi_add_abs(BigInt *left, const BigInt *right)
{
    size_t i;
    size_t n = left->length > right->length ? left->length : right->length;
    uint64_t carry = 0;
    if (!bi_reserve(left, n + 1)) {
        return 0;
    }
    if (left->length < n) {
        memset(left->limbs + left->length, 0, (n - left->length) * sizeof(uint32_t));
        left->length = n;
    }
    for (i = 0; i < n; ++i) {
        uint64_t sum = (uint64_t)left->limbs[i] + carry;
        if (i < right->length) {
            sum += right->limbs[i];
        }
        left->limbs[i] = (uint32_t)sum;
        carry = sum >> 32;
    }
    if (carry != 0) {
        left->limbs[left->length++] = (uint32_t)carry;
    }
    if (left->length != 0) {
        left->sign = 1;
    }
    return 1;
}

static void bi_subtract_abs(BigInt *left, const BigInt *right)
{
    size_t i;
    uint64_t borrow = 0;
    for (i = 0; i < left->length; ++i) {
        uint64_t a = left->limbs[i];
        uint64_t b = (i < right->length ? right->limbs[i] : 0U) + borrow;
        if (a < b) {
            left->limbs[i] = (uint32_t)(a + (1ULL << 32) - b);
            borrow = 1;
        } else {
            left->limbs[i] = (uint32_t)(a - b);
            borrow = 0;
        }
    }
    bi_normalize(left);
}

/* Shift left by a whole number of bytes (may be unaligned to limbs). */
static int bi_shift_left_bytes(BigInt *value, size_t bytes)
{
    size_t limb_shift;
    size_t bit_shift;
    size_t new_len;
    size_t i;
    if (value->length == 0 || bytes == 0) {
        return 1;
    }
    limb_shift = bytes / 4;
    bit_shift = (bytes % 4) * 8;
    new_len = value->length + limb_shift + (bit_shift != 0 ? 1 : 0);
    if (!bi_reserve(value, new_len)) {
        return 0;
    }
    if (bit_shift == 0) {
        memmove(value->limbs + limb_shift, value->limbs,
                value->length * sizeof(uint32_t));
        memset(value->limbs, 0, limb_shift * sizeof(uint32_t));
        value->length += limb_shift;
        return 1;
    }
    {
        uint32_t carry = 0;
        size_t old_len = value->length;
        for (i = old_len; i > 0; --i) {
            uint32_t limb = value->limbs[i - 1];
            value->limbs[i - 1 + limb_shift] =
                (limb << bit_shift) | carry;
            carry = limb >> (32 - bit_shift);
        }
        memset(value->limbs, 0, limb_shift * sizeof(uint32_t));
        value->length = old_len + limb_shift;
        if (carry != 0) {
            if (!bi_reserve(value, value->length + 1)) {
                return 0;
            }
            value->limbs[value->length++] = carry;
        }
    }
    return 1;
}

/* Big-endian bytes → little-endian limbs. */
static int bi_from_bytes_be(BigInt *value, const unsigned char *bytes, size_t length)
{
    size_t nlimbs;
    size_t i;
    if (length == 0) {
        value->length = 0;
        value->sign = 0;
        return 1;
    }
    nlimbs = (length + 3) / 4;
    if (!bi_reserve(value, nlimbs)) {
        return 0;
    }
    memset(value->limbs, 0, nlimbs * sizeof(uint32_t));
    /* Full 4-byte BE groups from the right (LSB). */
    i = length;
    while (i >= 4) {
        size_t limb = (length - i) / 4;
        i -= 4;
        value->limbs[limb] =
            ((uint32_t)bytes[i] << 24) |
            ((uint32_t)bytes[i + 1] << 16) |
            ((uint32_t)bytes[i + 2] << 8) |
            (uint32_t)bytes[i + 3];
    }
    if (i != 0) {
        size_t limb = (length - i) / 4;
        uint32_t v = 0;
        size_t k;
        for (k = 0; k < i; ++k) {
            v = (v << 8) | bytes[k];
        }
        value->limbs[limb] = v;
    }
    value->length = nlimbs;
    value->sign = 0;
    bi_normalize(value);
    return 1;
}

static int bi_from_decimal(BigInt *value, const char *text)
{
    size_t i;
    size_t length;
    if (text == NULL || text[0] == '\0') {
        return 0;
    }
    length = strlen(text);
    value->length = 0;
    value->sign = 0;
    for (i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
        if (!bi_multiply_small(value, 10) ||
            !bi_add_small(value, (unsigned int)(text[i] - '0'))) {
            return 0;
        }
    }
    bi_normalize(value);
    return 1;
}

static int bi_to_hex(const BigInt *value, char **text)
{
    static const char digits[] = "0123456789abcdef";
    size_t nbytes = bi_nbytes(value);
    size_t sign_chars = value->sign < 0 ? 1 : 0;
    size_t output_length;
    size_t position;
    size_t byte_index;
    char *result;
    if (nbytes > (SIZE_MAX - sign_chars - 1) / 2) {
        return 0;
    }
    output_length = sign_chars + (nbytes == 0 ? 1 : nbytes * 2);
    result = (char *)malloc(output_length + 1);
    if (result == NULL) {
        return 0;
    }
    position = 0;
    if (value->sign < 0) {
        result[position++] = '-';
    }
    if (nbytes == 0) {
        result[position++] = '0';
    } else {
        unsigned char top = bi_get_byte(value, nbytes - 1);
        if (top >= 16) {
            result[position++] = digits[top >> 4];
        }
        result[position++] = digits[top & 15];
        byte_index = nbytes - 1;
        while (byte_index > 0) {
            unsigned char byte = bi_get_byte(value, --byte_index);
            result[position++] = digits[byte >> 4];
            result[position++] = digits[byte & 15];
        }
    }
    result[position] = '\0';
    *text = result;
    return 1;
}

static int bi_to_big_endian(const BigInt *value, unsigned char **bytes, size_t *length)
{
    size_t nbytes = bi_nbytes(value);
    size_t i;
    unsigned char *result;
    if (nbytes == 0) {
        *bytes = NULL;
        *length = 0;
        return 1;
    }
    result = (unsigned char *)malloc(nbytes);
    if (result == NULL) {
        return 0;
    }
    for (i = 0; i < nbytes; ++i) {
        result[i] = bi_get_byte(value, nbytes - 1 - i);
    }
    *bytes = result;
    *length = nbytes;
    return 1;
}

/* Two's-complement XOR at byte width = max(nbytes)+1, matching Python int XOR. */
static int bi_xor_signed(const BigInt *left, const BigInt *right, BigInt *result)
{
    size_t i;

    /* Both non-negative: plain limb XOR (Python infinite-sign bits are 0). */
    if (left->sign >= 0 && right->sign >= 0) {
        size_t n = left->length > right->length ? left->length : right->length;
        if (!bi_reserve(result, n == 0 ? 1 : n)) {
            return 0;
        }
        for (i = 0; i < n; ++i) {
            uint32_t a = i < left->length ? left->limbs[i] : 0;
            uint32_t b = i < right->length ? right->limbs[i] : 0;
            result->limbs[i] = a ^ b;
        }
        result->length = n;
        result->sign = n == 0 ? 0 : 1;
        bi_normalize(result);
        return 1;
    }

    {
        size_t ln = bi_nbytes(left);
        size_t rn = bi_nbytes(right);
        size_t width = ln > rn ? ln : rn;
        unsigned char *buf;
        unsigned char *a;
        unsigned char *b;
        int negative;
        BigInt output;
        if (width == SIZE_MAX || width > (SIZE_MAX / 2) - 1) {
            return 0;
        }
        ++width;
        buf = (unsigned char *)calloc(width * 2, 1);
        if (buf == NULL) {
            return 0;
        }
        a = buf;
        b = buf + width;
        for (i = 0; i < ln; ++i) {
            a[i] = bi_get_byte(left, i);
        }
        for (i = 0; i < rn; ++i) {
            b[i] = bi_get_byte(right, i);
        }
        if (left->sign < 0) {
            unsigned int carry = 1;
            for (i = 0; i < width; ++i) {
                unsigned int v = (unsigned int)(a[i] ^ 0xffU) + carry;
                a[i] = (unsigned char)v;
                carry = v >> 8;
            }
        }
        if (right->sign < 0) {
            unsigned int carry = 1;
            for (i = 0; i < width; ++i) {
                unsigned int v = (unsigned int)(b[i] ^ 0xffU) + carry;
                b[i] = (unsigned char)v;
                carry = v >> 8;
            }
        }
        for (i = 0; i < width; ++i) {
            a[i] ^= b[i];
        }
        negative = (a[width - 1] & 0x80U) != 0;
        if (negative) {
            unsigned int carry = 1;
            for (i = 0; i < width; ++i) {
                unsigned int v = (unsigned int)(a[i] ^ 0xffU) + carry;
                a[i] = (unsigned char)v;
                carry = v >> 8;
            }
        }
        bi_init(&output);
        {
            size_t nlimbs = (width + 3) / 4;
            if (!bi_reserve(&output, nlimbs)) {
                free(buf);
                return 0;
            }
            memset(output.limbs, 0, nlimbs * sizeof(uint32_t));
            for (i = 0; i < width; ++i) {
                output.limbs[i / 4] |= (uint32_t)a[i] << (8 * (i % 4));
            }
            output.length = nlimbs;
            output.sign = negative ? -1 : 1;
        }
        bi_normalize(&output);
        bi_clear(result);
        *result = output;
        free(buf);
        return 1;
    }
}

static int factorials_reserve(Factorials *facts, size_t count)
{
    BigInt *grown;
    size_t capacity;
    size_t i;
    if (count <= facts->capacity) {
        return 1;
    }
    capacity = facts->capacity < 64 ? 64 : facts->capacity;
    while (capacity < count) {
        if (capacity > SIZE_MAX / 2 / sizeof(BigInt)) {
            return 0;
        }
        capacity *= 2;
    }
    grown = (BigInt *)realloc(facts->values, capacity * sizeof(BigInt));
    if (grown == NULL) {
        return 0;
    }
    for (i = facts->capacity; i < capacity; ++i) {
        bi_init(&grown[i]);
    }
    facts->values = grown;
    facts->capacity = capacity;
    return 1;
}

/* Max injective block int is < (B+1)*256^B; only need m! past that. */
static int factorials_initialize(Factorials *facts, size_t block_size)
{
    unsigned int i;
    BigInt limit;
    if (facts->ready) {
        /* Grow if a larger B needs more entries. */
        bi_init(&limit);
        if (!bi_set_u32(&limit, (unsigned int)(block_size + 1)) ||
            !bi_shift_left_bytes(&limit, block_size)) {
            bi_clear(&limit);
            return 0;
        }
        if (facts->count > 0 &&
            bi_compare_abs(&facts->values[facts->count - 1], &limit) > 0) {
            bi_clear(&limit);
            return 1;
        }
        i = (unsigned int)facts->count + 1;
        bi_clear(&limit);
    } else {
        facts->values = NULL;
        facts->capacity = 0;
        facts->count = 0;
        i = 1;
    }
    bi_init(&limit);
    if (!bi_set_u32(&limit, (unsigned int)(block_size + 1)) ||
        !bi_shift_left_bytes(&limit, block_size)) {
        bi_clear(&limit);
        return 0;
    }
    if (facts->count == 0) {
        if (!factorials_reserve(facts, 1) || !bi_set_u32(&facts->values[0], 1)) {
            bi_clear(&limit);
            return 0;
        }
        /* 1! always stored; continue from 2 like Python's loop. */
        facts->count = 1;
        if (bi_compare_abs(&facts->values[0], &limit) > 0) {
            facts->ready = 1;
            bi_clear(&limit);
            return 1;
        }
        i = 2;
    } else {
        i = (unsigned int)facts->count + 1;
    }
    for (;;) {
        if (!factorials_reserve(facts, facts->count + 1)) {
            bi_clear(&limit);
            return 0;
        }
        if (!bi_copy(&facts->values[facts->count],
                     &facts->values[facts->count - 1]) ||
            !bi_multiply_small(&facts->values[facts->count], i)) {
            bi_clear(&limit);
            return 0;
        }
        facts->count++;
        if (bi_compare_abs(&facts->values[facts->count - 1], &limit) > 0) {
            break;
        }
        i++;
    }
    facts->ready = 1;
    bi_clear(&limit);
    return 1;
}

static Factorials g_facts;
static int g_facts_ready = 0;

static Factorials *factorials_global(size_t block_size)
{
    if (!g_facts_ready) {
        memset(&g_facts, 0, sizeof(g_facts));
        if (!factorials_initialize(&g_facts, block_size)) {
            return NULL;
        }
        g_facts_ready = 1;
    } else if (!factorials_initialize(&g_facts, block_size)) {
        return NULL;
    }
    return &g_facts;
}

static size_t highest_factorial(const BigInt *number, const Factorials *facts)
{
    size_t low = 0;
    size_t high;
    size_t answer = 0;
    if (facts->count == 0) {
        return 0;
    }
    high = facts->count - 1;
    while (low <= high) {
        size_t middle = low + (high - low) / 2;
        if (bi_compare_abs(&facts->values[middle], number) <= 0) {
            answer = middle + 1;
            low = middle + 1;
        } else {
            if (middle == 0) {
                break;
            }
            high = middle - 1;
        }
    }
    return answer;
}

/* N = used * 256^B + body (body big-endian, zero-padded to B; empty → 0x80..). */
static int make_block_integer(const unsigned char *bytes, size_t length,
                              size_t block_size, BigInt *number)
{
    size_t used = length > block_size ? block_size : length;
    size_t nlimbs;
    size_t i;
    if (block_size == 0 || block_size > SIZE_MAX / 2 || block_size > UINT_MAX) {
        return 0;
    }
    /* Fast path: B multiple of 4 → body is whole limbs, length sits in next limb. */
    if ((block_size & 3U) == 0) {
        size_t body_limbs = block_size / 4;
        nlimbs = body_limbs + 1;
        if (!bi_reserve(number, nlimbs)) {
            return 0;
        }
        memset(number->limbs, 0, nlimbs * sizeof(uint32_t));
        if (used != 0) {
            for (i = 0; i < used; ++i) {
                size_t le = block_size - 1 - i;
                number->limbs[le / 4] |= (uint32_t)bytes[i] << (8 * (le % 4));
            }
        } else {
            size_t le = block_size - 1;
            number->limbs[le / 4] |= (uint32_t)0x80U << (8 * (le % 4));
        }
        number->limbs[body_limbs] = (uint32_t)used;
        number->length = nlimbs;
        number->sign = 1;
        bi_normalize(number);
        return 1;
    }
    {
        unsigned char stack_body[256];
        unsigned char *body;
        BigInt body_value;
        int heap = 0;
        int ok = 0;
        if (block_size <= sizeof(stack_body)) {
            body = stack_body;
            memset(body, 0, block_size);
        } else {
            body = (unsigned char *)calloc(block_size, 1);
            if (body == NULL) {
                return 0;
            }
            heap = 1;
        }
        if (used != 0) {
            memcpy(body, bytes, used);
        } else {
            body[0] = 0x80;
        }
        bi_init(&body_value);
        if (!bi_from_bytes_be(&body_value, body, block_size) ||
            !bi_set_u32(number, (uint32_t)used) ||
            !bi_shift_left_bytes(number, block_size) ||
            !bi_add_abs(number, &body_value)) {
            goto cleanup;
        }
        ok = 1;
    cleanup:
        if (heap) {
            free(body);
        }
        bi_clear(&body_value);
        return ok;
    }
}

static int hex_digit_value(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

static size_t bi_hex_text_width(const BigInt *value)
{
    size_t nbytes;
    size_t mag;
    if (value->sign == 0 || value->length == 0) {
        return 1;
    }
    nbytes = bi_nbytes(value);
    mag = nbytes * 2;
    if (bi_get_byte(value, nbytes - 1) < 16U) {
        --mag;
    }
    return (value->sign < 0 ? 1U : 0U) + mag;
}

static int mask_from_nibbles(BigInt *mask, size_t width,
                            int (*nibble_at)(void *ctx, size_t pos), void *ctx)
{
    size_t nbytes = width / 2 + width % 2;
    size_t nlimbs = (nbytes + 3) / 4;
    size_t i;
    if (!bi_reserve(mask, nlimbs == 0 ? 1 : nlimbs)) {
        return 0;
    }
    memset(mask->limbs, 0, nlimbs * sizeof(uint32_t));
    for (i = 0; i < nbytes; ++i) {
        size_t low_pos = width - 1 - 2 * i;
        size_t high_pos = 2 * i + 1 < width ? width - 2 - 2 * i : (size_t)-1;
        int low = nibble_at(ctx, low_pos);
        int high = high_pos == (size_t)-1 ? 0 : nibble_at(ctx, high_pos);
        if (low < 0 || high < 0) {
            return 0;
        }
        mask->limbs[i / 4] |=
            (uint32_t)((high << 4) | low) << (8 * (i % 4));
    }
    mask->length = nlimbs;
    mask->sign = 0;
    bi_normalize(mask);
    return 1;
}

typedef struct {
    const char *hex;
    size_t period;
} HexNibbleCtx;

static int hex_nibble_at(void *ctx, size_t pos)
{
    HexNibbleCtx *c = (HexNibbleCtx *)ctx;
    return hex_digit_value(c->hex[pos % c->period]);
}

typedef struct {
    const unsigned char *bytes;
    size_t length;
} BytesNibbleCtx;

static int bytes_nibble_at(void *ctx, size_t pos)
{
    BytesNibbleCtx *c = (BytesNibbleCtx *)ctx;
    size_t period = c->length * 2;
    size_t d;
    unsigned char byte;
    if (period == 0) {
        return -1;
    }
    d = pos % period;
    byte = c->bytes[d / 2];
    return (d % 2 == 0) ? (int)(byte >> 4) : (int)(byte & 15U);
}

static int xor_tiled_message(BigInt *kappa, const char *message_hex)
{
    HexNibbleCtx ctx;
    BigInt mask;
    int ok;
    ctx.hex = message_hex;
    ctx.period = strlen(message_hex);
    if (ctx.period == 0) {
        return 1;
    }
    bi_init(&mask);
    if (!mask_from_nibbles(&mask, bi_hex_text_width(kappa), hex_nibble_at, &ctx)) {
        bi_clear(&mask);
        return 0;
    }
    ok = bi_xor_signed(&mask, kappa, kappa);
    bi_clear(&mask);
    return ok;
}

static int xor_tiled_message_bytes(BigInt *kappa, const unsigned char *bytes,
                                   size_t length)
{
    BytesNibbleCtx ctx;
    BigInt mask;
    int ok;
    ctx.bytes = bytes;
    ctx.length = length;
    if (length == 0) {
        return 1;
    }
    bi_init(&mask);
    if (!mask_from_nibbles(&mask, bi_hex_text_width(kappa), bytes_nibble_at, &ctx)) {
        bi_clear(&mask);
        return 0;
    }
    ok = bi_xor_signed(&mask, kappa, kappa);
    bi_clear(&mask);
    return ok;
}

static int block_kappa(const unsigned char *bytes, size_t length,
                       size_t block_size, const Factorials *facts, BigInt *kappa);

static int block_digest(const unsigned char *bytes, size_t length, size_t block_size,
                        const Factorials *facts, BigInt *kappa, const char *message_hex)
{
    if (!block_kappa(bytes, length, block_size, facts, kappa)) {
        return 0;
    }
    if (message_hex == NULL) {
        return xor_tiled_message_bytes(kappa, bytes, length);
    }
    return xor_tiled_message(kappa, message_hex);
}

/*
 * Factoradic mix. Digits via grouped 32-bit division; seed chain is
 * (seed, prev) = (seed * unique + prev, seed) from prev = 1, all on native
 * limbs (no byte↔word copies).
 */
static int block_kappa(const unsigned char *bytes, size_t length,
                       size_t block_size, const Factorials *facts, BigInt *kappa)
{
    BigInt seed;
    BigInt padded;
    BigInt adjustment;
    unsigned int stack_digits[512];
    unsigned int *digits = stack_digits;
    uint64_t stack64[576];
    uint64_t *w64 = NULL;
    uint64_t *wp = NULL;
    size_t n64;
    size_t cap64;
    size_t count;
    size_t highest;
    size_t place;
    size_t i;
    int ok = 0;
    int heap64 = 0;

    bi_init(&seed);
    bi_init(&padded);
    bi_init(&adjustment);
    if (!bi_from_bytes_be(&seed, bytes, length) ||
        !make_block_integer(bytes, length, block_size, &padded)) {
        goto cleanup;
    }
    highest = highest_factorial(&padded, facts);
    /* adjustment = 2*seed*m + 1, computed before the unique-value chain. */
    if (!bi_copy(&adjustment, &seed) ||
        !bi_multiply_small(&adjustment, (unsigned int)(2 * highest)) ||
        !bi_add_small(&adjustment, 1)) {
        goto cleanup;
    }

    if (highest > sizeof(stack_digits) / sizeof(stack_digits[0])) {
        digits = (unsigned int *)malloc(highest * sizeof(*digits));
        if (digits == NULL) {
            goto cleanup;
        }
    }

    /*
     * One u64 buffer for factoradic division then the unique-value chain.
     * Each mix step grows s by at most bit_length(u_max + 1) bits, where
     * u_max = (m + 1)^2.
     */
    n64 = (padded.length + 1) / 2;
    {
        uint64_t u_max = (uint64_t)(highest + 1) * (highest + 1) + 1;
        size_t u_bits = 0;
        while (u_max != 0) {
            ++u_bits;
            u_max >>= 1;
        }
        cap64 = n64 + (seed.length + 1) / 2 + (highest * u_bits) / 64 + 8;
    }
    if (cap64 < 8) {
        cap64 = 8;
    }
    if (2 * cap64 <= sizeof(stack64) / sizeof(stack64[0])) {
        w64 = stack64;
    } else {
        w64 = (uint64_t *)malloc(2 * cap64 * sizeof(*w64));
        if (w64 == NULL) {
            goto cleanup;
        }
        heap64 = 1;
    }
    wp = w64 + cap64;
    memset(w64, 0, 2 * cap64 * sizeof(*w64));
    for (i = 0; i < padded.length; ++i) {
        w64[i / 2] |= (uint64_t)padded.limbs[i] << (32 * (i % 2));
    }
    n64 = (padded.length + 1) / 2;
    while (n64 > 0 && w64[n64 - 1] == 0) {
        --n64;
    }

    /* Factoradic digits via u64 limbs; group divisors up to 64-bit product. */
    place = 1;
    while (place <= highest) {
        uint64_t divisor = place + 1;
        uint64_t remainder = 0;
        size_t group = 1;
        while (place + group <= highest) {
            uint64_t next = place + group + 1;
            if (divisor > UINT64_MAX / next) {
                break;
            }
            divisor *= next;
            ++group;
        }
        for (i = n64; i > 0; --i) {
            uint64_t limb = w64[i - 1];
            remainder = div_128_64(remainder, &limb, divisor);
            w64[i - 1] = limb;
        }
        while (n64 > 0 && w64[n64 - 1] == 0) {
            --n64;
        }
        for (i = 0; i < group; ++i) {
            digits[place - 1 + i] = (unsigned int)(remainder % (place + i + 1));
            remainder /= place + i + 1;
        }
        place += group;
    }

    /*
     * Chain unique values like Rust chain_unique_vals: (s, p) ↦ (s·u + p, s)
     * from p = 1, composing steps into the matrix [[a, b], [c, d]] while its
     * entries stay below 2^62, on the s (w64) and p (wp) u64 buffers.
     */
    memset(w64, 0, 2 * cap64 * sizeof(*w64));
    for (i = 0; i < seed.length; ++i) {
        w64[i / 2] |= (uint64_t)seed.limbs[i] << (32 * (i % 2));
    }
    wp[0] = 1;
    n64 = (seed.length + 1) / 2;
    if (n64 == 0) {
        n64 = 1;
    }
    place = highest;
    while (place > 0) {
        const uint64_t limit = (uint64_t)1 << 62;
        uint64_t a = 1;
        uint64_t b = 0;
        uint64_t c = 0;
        uint64_t d = 1;
        uint64_t cs = 0;
        uint64_t cp = 0;
        while (place > 0) {
            uint64_t u =
                (uint64_t)digits[place - 1] * (highest + 1) + (uint64_t)place + 1;
            uint64_t na;
            uint64_t nb;
            if (a > (limit - 1 - c) / u || b > (limit - 1 - d) / u) {
                break;
            }
            na = a * u + c;
            nb = b * u + d;
            c = a;
            d = b;
            a = na;
            b = nb;
            --place;
        }
        for (i = 0; i < n64; ++i) {
            uint64_t s = w64[i];
            uint64_t p = wp[i];
            mac2_u64(s, a, p, b, &cs, &w64[i]);
            mac2_u64(s, c, p, d, &cp, &wp[i]);
        }
        if (cs != 0 || cp != 0) {
            if (n64 >= cap64) {
                goto cleanup;
            }
            w64[n64] = cs;
            wp[n64] = cp;
            ++n64;
        }
    }
    while (n64 > 0 && w64[n64 - 1] == 0) {
        --n64;
    }
    count = n64 * 2;
    if (!bi_reserve(&seed, count == 0 ? 1 : count)) {
        goto cleanup;
    }
    for (i = 0; i < n64; ++i) {
        seed.limbs[2 * i] = (uint32_t)w64[i];
        seed.limbs[2 * i + 1] = (uint32_t)(w64[i] >> 32);
    }
    seed.length = count;
    seed.sign = count == 0 ? 0 : 1;
    bi_normalize(&seed);

    if (bi_compare_abs(&seed, &adjustment) >= 0) {
        bi_subtract_abs(&seed, &adjustment);
    } else {
        bi_subtract_abs(&adjustment, &seed);
        bi_clear(&seed);
        seed = adjustment;
        bi_init(&adjustment);
        seed.sign = -1;
    }
    bi_clear(kappa);
    *kappa = seed;
    bi_init(&seed);
    ok = 1;
cleanup:
    if (heap64) {
        free(w64);
    }
    if (digits != stack_digits) {
        free(digits);
    }
    bi_clear(&seed);
    bi_clear(&padded);
    bi_clear(&adjustment);
    return ok;
}

static size_t bi_abs_bit_length(const BigInt *value)
{
    size_t bits;
    uint32_t top;
    if (value->sign == 0 || value->length == 0) {
        return 0;
    }
    bits = (value->length - 1) * 32;
    top = value->limbs[value->length - 1];
    while (top != 0) {
        ++bits;
        top >>= 1;
    }
    return bits;
}

static int bi_or_one(BigInt *value)
{
    if (value->sign == 0) {
        return bi_set_u32(value, 1);
    }
    if ((value->limbs[0] & 1U) != 0) {
        return 1;
    }
    if (value->sign > 0) {
        return bi_add_small(value, 1);
    }
    {
        BigInt one;
        bi_init(&one);
        if (!bi_set_u32(&one, 1)) {
            return 0;
        }
        bi_subtract_abs(value, &one);
        bi_clear(&one);
        if (value->length == 0) {
            value->sign = 0;
        }
        return 1;
    }
}

static int bi_mul_abs(const BigInt *left, const BigInt *right, BigInt *out)
{
    size_t ln = left->length;
    size_t rn = right->length;
    size_t i;
    size_t j;
    uint32_t stack_ow[256];
    uint32_t *ow;
    int heap = 0;
    if (left->sign == 0 || right->sign == 0 || ln == 0 || rn == 0) {
        bi_clear(out);
        return bi_set_u32(out, 0);
    }
    if (ln > SIZE_MAX - rn) {
        return 0;
    }
    if (ln + rn <= sizeof(stack_ow) / sizeof(stack_ow[0])) {
        ow = stack_ow;
        memset(ow, 0, (ln + rn) * sizeof(uint32_t));
    } else {
        ow = (uint32_t *)calloc(ln + rn, sizeof(*ow));
        if (ow == NULL) {
            return 0;
        }
        heap = 1;
    }
    for (i = 0; i < ln; ++i) {
        uint64_t carry = 0;
        uint32_t li = left->limbs[i];
        if (li == 0) {
            continue;
        }
        for (j = 0; j < rn; ++j) {
            uint64_t product =
                (uint64_t)ow[i + j] + (uint64_t)li * right->limbs[j] + carry;
            ow[i + j] = (uint32_t)product;
            carry = product >> 32;
        }
        ow[i + rn] = (uint32_t)carry;
    }
    if (!bi_reserve(out, ln + rn)) {
        if (heap) {
            free(ow);
        }
        return 0;
    }
    memcpy(out->limbs, ow, (ln + rn) * sizeof(uint32_t));
    out->length = ln + rn;
    out->sign = 1;
    bi_normalize(out);
    if (heap) {
        free(ow);
    }
    return 1;
}

static int bi_add_signed(BigInt *left, const BigInt *right)
{
    if (right->sign == 0) {
        return 1;
    }
    if (left->sign == 0) {
        return bi_copy(left, right);
    }
    if (left->sign == right->sign) {
        if (!bi_add_abs(left, right)) {
            return 0;
        }
        left->sign = right->sign;
        return 1;
    }
    if (bi_compare_abs(left, right) >= 0) {
        bi_subtract_abs(left, right);
        return 1;
    }
    {
        BigInt tmp;
        bi_init(&tmp);
        if (!bi_copy(&tmp, right)) {
            return 0;
        }
        bi_subtract_abs(&tmp, left);
        bi_clear(left);
        *left = tmp;
        return 1;
    }
}

static int bi_mask_low_bits(BigInt *value, size_t W)
{
    size_t nbytes;
    size_t rem;
    size_t nlimbs;
    size_t i;
    if (W == 0) {
        bi_clear(value);
        return bi_set_u32(value, 0);
    }
    nbytes = (W + 7) / 8;
    rem = W % 8;
    nlimbs = (nbytes + 3) / 4;
    if (value->sign >= 0) {
        if (value->length > nlimbs) {
            value->length = nlimbs;
        }
        if (nlimbs > 0 && value->length == nlimbs) {
            size_t used = nbytes - (nlimbs - 1) * 4; /* 1..4 */
            if (used < 4) {
                value->limbs[nlimbs - 1] &= (1U << (8 * used)) - 1U;
            }
        }
        if (rem != 0 && nbytes > 0 && value->length > 0) {
            size_t last = nbytes - 1;
            size_t limb = last / 4;
            size_t shift = 8 * (last % 4);
            if (limb < value->length) {
                uint32_t byte = (value->limbs[limb] >> shift) & 0xffU;
                byte &= (1U << rem) - 1U;
                value->limbs[limb] =
                    (value->limbs[limb] & ~(0xffU << shift)) | (byte << shift);
            }
        }
        bi_normalize(value);
        return 1;
    }
    /* Negative: two's complement truncate to W bits as unsigned. */
    {
        unsigned char *twos;
        size_t out_limbs;
        if (nbytes == SIZE_MAX) {
            return 0;
        }
        twos = (unsigned char *)calloc(nbytes, 1);
        if (twos == NULL) {
            return 0;
        }
        for (i = 0; i < nbytes; ++i) {
            twos[i] = bi_get_byte(value, i);
        }
        {
            unsigned int carry = 1;
            for (i = 0; i < nbytes; ++i) {
                unsigned int v = (unsigned int)(twos[i] ^ 0xffU) + carry;
                twos[i] = (unsigned char)v;
                carry = v >> 8;
            }
        }
        if (rem != 0) {
            twos[nbytes - 1] &= (unsigned char)((1U << rem) - 1U);
        }
        out_limbs = (nbytes + 3) / 4;
        bi_clear(value);
        if (!bi_reserve(value, out_limbs == 0 ? 1 : out_limbs)) {
            free(twos);
            return 0;
        }
        memset(value->limbs, 0, out_limbs * sizeof(uint32_t));
        for (i = 0; i < nbytes; ++i) {
            value->limbs[i / 4] |= (uint32_t)twos[i] << (8 * (i % 4));
        }
        value->length = out_limbs;
        value->sign = 1;
        bi_normalize(value);
        free(twos);
        return 1;
    }
}

static int bi_set_u64(BigInt *value, uint64_t number)
{
    uint32_t lo = (uint32_t)number;
    uint32_t hi = (uint32_t)(number >> 32);
    if (hi == 0) {
        return bi_set_u32(value, lo);
    }
    if (!bi_reserve(value, 2)) {
        return 0;
    }
    value->limbs[0] = lo;
    value->limbs[1] = hi;
    value->length = 2;
    value->sign = 1;
    return 1;
}

/* Low `width` bits set. Matches Python `(1 << width) - 1`. */
static int bi_fill_mask(BigInt *value, size_t width)
{
    size_t nlimbs;
    size_t rem;
    size_t i;
    if (width == 0) {
        return bi_set_u32(value, 0);
    }
    nlimbs = (width + 31) / 32;
    if (!bi_reserve(value, nlimbs)) {
        return 0;
    }
    for (i = 0; i < nlimbs; ++i) {
        value->limbs[i] = 0xffffffffu;
    }
    rem = width % 32;
    if (rem != 0) {
        value->limbs[nlimbs - 1] = (1u << rem) - 1u;
    }
    value->length = nlimbs;
    value->sign = 1;
    bi_normalize(value);
    return 1;
}

static int bi_shl_bits(const BigInt *src, size_t shift, BigInt *dest)
{
    size_t limb_sh;
    unsigned bit_sh;
    size_t n;
    size_t out_n;
    size_t i;
    uint32_t *buf;
    if (src->sign == 0 || src->length == 0) {
        return bi_set_u32(dest, 0);
    }
    if (shift == 0) {
        return bi_copy(dest, src);
    }
    limb_sh = shift / 32;
    bit_sh = (unsigned)(shift % 32);
    n = src->length;
    if (n > SIZE_MAX - limb_sh - 1) {
        return 0;
    }
    out_n = n + limb_sh + 1;
    buf = (uint32_t *)calloc(out_n, sizeof(uint32_t));
    if (buf == NULL) {
        return 0;
    }
    if (bit_sh == 0) {
        memcpy(buf + limb_sh, src->limbs, n * sizeof(uint32_t));
    } else {
        uint32_t carry = 0;
        for (i = 0; i < n; ++i) {
            uint64_t v = ((uint64_t)src->limbs[i] << bit_sh) | carry;
            buf[i + limb_sh] = (uint32_t)v;
            carry = (uint32_t)(v >> 32);
        }
        buf[n + limb_sh] = carry;
    }
    if (!bi_reserve(dest, out_n)) {
        free(buf);
        return 0;
    }
    memcpy(dest->limbs, buf, out_n * sizeof(uint32_t));
    dest->length = out_n;
    dest->sign = 1;
    bi_normalize(dest);
    free(buf);
    return 1;
}

static int bi_shr_bits(const BigInt *src, size_t shift, BigInt *dest)
{
    size_t limb_sh;
    unsigned bit_sh;
    size_t n;
    size_t out_n;
    size_t i;
    uint32_t *buf;
    if (src->sign == 0 || src->length == 0) {
        return bi_set_u32(dest, 0);
    }
    limb_sh = shift / 32;
    bit_sh = (unsigned)(shift % 32);
    n = src->length;
    if (limb_sh >= n) {
        return bi_set_u32(dest, 0);
    }
    out_n = n - limb_sh;
    buf = (uint32_t *)calloc(out_n, sizeof(uint32_t));
    if (buf == NULL) {
        return 0;
    }
    if (bit_sh == 0) {
        memcpy(buf, src->limbs + limb_sh, out_n * sizeof(uint32_t));
    } else {
        for (i = 0; i < out_n; ++i) {
            uint32_t lo = src->limbs[i + limb_sh] >> bit_sh;
            uint32_t hi = 0;
            if (i + limb_sh + 1 < n) {
                hi = src->limbs[i + limb_sh + 1] << (32 - bit_sh);
            }
            buf[i] = lo | hi;
        }
    }
    if (!bi_reserve(dest, out_n)) {
        free(buf);
        return 0;
    }
    memcpy(dest->limbs, buf, out_n * sizeof(uint32_t));
    dest->length = out_n;
    dest->sign = 1;
    bi_normalize(dest);
    free(buf);
    return 1;
}

static int bi_mul_signed(const BigInt *left, const BigInt *right, BigInt *out)
{
    int neg;
    if (left->sign == 0 || right->sign == 0) {
        return bi_set_u32(out, 0);
    }
    neg = (left->sign < 0) != (right->sign < 0);
    if (!bi_mul_abs(left, right, out)) {
        return 0;
    }
    out->sign = neg ? -1 : 1;
    return 1;
}

/* Python `<<`. A negative value stays negative. */
static int bi_shl_signed(const BigInt *src, size_t shift, BigInt *dest)
{
    int sign = src->sign;
    if (!bi_shl_bits(src, shift, dest)) {
        return 0;
    }
    if (dest->sign != 0) {
        dest->sign = sign < 0 ? -1 : 1;
    }
    return 1;
}

/* Python `>>` (floor division by 2^shift). */
static int bi_shr_floor(const BigInt *src, size_t shift, BigInt *dest)
{
    BigInt absv;
    BigInt bias;
    BigInt sum;
    int ok = 0;
    if (src->sign >= 0) {
        return bi_shr_bits(src, shift, dest);
    }
    if (shift == 0) {
        return bi_copy(dest, src);
    }
    bi_init(&absv);
    bi_init(&bias);
    bi_init(&sum);
    if (!bi_copy(&absv, src)) {
        goto done;
    }
    absv.sign = 1;
    if (!bi_fill_mask(&bias, shift) || !bi_copy(&sum, &absv) ||
        !bi_add_signed(&sum, &bias) || !bi_shr_bits(&sum, shift, dest)) {
        goto done;
    }
    if (dest->sign != 0) {
        dest->sign = -1;
    }
    ok = 1;
done:
    bi_clear(&absv);
    bi_clear(&bias);
    bi_clear(&sum);
    return ok;
}

/* Python `n % (2^width - 1)`, remainder in `0 .. modulus-1`. */
static int bi_mod_mersenne(const BigInt *n, size_t width, BigInt *dest)
{
    BigInt acc;
    BigInt low;
    BigInt high;
    BigInt modulus;
    int negative;
    int ok = 0;
    if (n->sign == 0 || width == 0) {
        return bi_set_u32(dest, 0);
    }
    negative = n->sign < 0;
    bi_init(&acc);
    bi_init(&low);
    bi_init(&high);
    bi_init(&modulus);
    if (!bi_copy(&acc, n) || !bi_fill_mask(&modulus, width)) {
        goto done;
    }
    acc.sign = 1;
    while (bi_abs_bit_length(&acc) > width) {
        if (!bi_copy(&low, &acc) || !bi_mask_low_bits(&low, width) ||
            !bi_shr_bits(&acc, width, &high)) {
            goto done;
        }
        bi_clear(&acc);
        bi_init(&acc);
        if (!bi_copy(&acc, &low) || !bi_add_signed(&acc, &high)) {
            goto done;
        }
    }
    if (bi_compare_abs(&acc, &modulus) == 0) {
        ok = bi_set_u32(dest, 0);
        goto done;
    }
    if (negative && acc.sign != 0) {
        if (!bi_copy(dest, &modulus)) {
            goto done;
        }
        bi_subtract_abs(dest, &acc);
        ok = 1;
        goto done;
    }
    ok = bi_copy(dest, &acc);
done:
    bi_clear(&acc);
    bi_clear(&low);
    bi_clear(&high);
    bi_clear(&modulus);
    return ok;
}

static int bi_xor_shift_bit(BigInt *value, int bit, size_t shift)
{
    BigInt one;
    BigInt shifted;
    BigInt out;
    int ok = 1;
    if (!bit) {
        return 1;
    }
    bi_init(&one);
    bi_init(&shifted);
    bi_init(&out);
    if (!bi_set_u32(&one, 1) || !bi_shl_signed(&one, shift, &shifted) ||
        !bi_xor_signed(value, &shifted, &out) || !bi_copy(value, &out)) {
        ok = 0;
    }
    bi_clear(&one);
    bi_clear(&shifted);
    bi_clear(&out);
    return ok;
}

/* Python `_mix_fold(state, block_k, block_size_bytes)`. */
static int mix_fold(const BigInt *state_in, const BigInt *block_in,
                    size_t block_size, BigInt *out)
{
    BigInt x;
    BigInt y;
    BigInt add;
    BigInt mixc;
    BigInt spread;
    BigInt t1;
    BigInt t2;
    BigInt x_factor;
    BigInt y_factor;
    BigInt mixed;
    BigInt factor;
    BigInt folded;
    size_t width;
    size_t ybits;
    int x_odd;
    int y_odd;
    int ok = 0;

    bi_init(&x);
    bi_init(&y);
    bi_init(&add);
    bi_init(&mixc);
    bi_init(&spread);
    bi_init(&t1);
    bi_init(&t2);
    bi_init(&x_factor);
    bi_init(&y_factor);
    bi_init(&mixed);
    bi_init(&factor);
    bi_init(&folded);
    if (!bi_copy(&x, block_in) || !bi_copy(&y, state_in) ||
        !bi_set_u64(&add, 0xD1B54A32D192ED03ULL) ||
        !bi_set_u64(&mixc, 0xBF58476D1CE4E5B9ULL) ||
        !bi_set_u64(&spread, 0x9E3779B97F4A7C15ULL)) {
        goto done;
    }
    width = bi_abs_bit_length(&x);
    ybits = bi_abs_bit_length(&y);
    if (ybits > width) {
        width = ybits;
    }
    if (block_size > SIZE_MAX / 16) {
        goto done;
    }
    if (block_size * 16 > width) {
        width = block_size * 16;
    }
    if (width < 1) {
        width = 1;
    }
    x_odd = x.sign != 0 && x.length > 0 && (x.limbs[0] & 1u) != 0;
    y_odd = y.sign != 0 && y.length > 0 && (y.limbs[0] & 1u) != 0;
    if (!bi_shl_signed(&y, 2, &t1) || !bi_xor_signed(&x, &t1, &t2) ||
        !bi_xor_signed(&t2, &mixc, &x_factor) || !bi_or_one(&x_factor) ||
        !bi_xor_shift_bit(&x_factor, x_odd, 11) ||
        !bi_xor_shift_bit(&x_factor, x_odd, 23) ||
        !bi_xor_shift_bit(&x_factor, x_odd, 41) ||
        !bi_shl_signed(&x, 1, &t1) || !bi_xor_signed(&y, &t1, &t2) ||
        !bi_xor_signed(&t2, &add, &y_factor) || !bi_or_one(&y_factor) ||
        !bi_xor_shift_bit(&y_factor, y_odd, 7) ||
        !bi_xor_shift_bit(&y_factor, y_odd, 19) ||
        !bi_xor_shift_bit(&y_factor, y_odd, 37)) {
        goto done;
    }
    if (!bi_copy(&t1, &x) || !bi_add_signed(&t1, &y) || !bi_add_signed(&t1, &add) ||
        !bi_mul_signed(&t1, &x_factor, &t2) ||
        !bi_mul_signed(&t2, &y_factor, &mixed) ||
        !bi_shr_floor(&y, 7, &t1) || !bi_xor_signed(&mixed, &t1, &t2) ||
        !bi_shr_floor(&x, 19, &t1) || !bi_xor_signed(&t2, &t1, &mixed) ||
        !bi_mul_signed(&x, &spread, &t1) || !bi_shr_floor(&t1, 3, &t2) ||
        !bi_xor_signed(&mixed, &t2, &t1) || !bi_copy(&mixed, &t1) ||
        !bi_mod_mersenne(&mixed, width, &t2) || !bi_copy(&mixed, &t2)) {
        goto done;
    }
    if (!bi_shl_signed(&x, 1, &t1) || !bi_xor_signed(&mixed, &t1, &factor) ||
        !bi_shl_signed(&y, 3, &t1) || !bi_xor_signed(&factor, &t1, &t2) ||
        !bi_xor_signed(&t2, &add, &factor) || !bi_or_one(&factor) ||
        !bi_mul_signed(&mixed, &factor, &folded) ||
        !bi_shr_floor(&mixed, 17, &t1) || !bi_xor_signed(&folded, &t1, &t2) ||
        !bi_shr_floor(&x, 11, &t1) || !bi_xor_signed(&t2, &t1, &folded) ||
        !bi_mul_signed(&x, &spread, &t1) || !bi_shr_floor(&t1, 5, &t2) ||
        !bi_xor_signed(&folded, &t2, &t1) ||
        !bi_mod_mersenne(&t1, width, out)) {
        goto done;
    }
    ok = 1;
done:
    bi_clear(&x);
    bi_clear(&y);
    bi_clear(&add);
    bi_clear(&mixc);
    bi_clear(&spread);
    bi_clear(&t1);
    bi_clear(&t2);
    bi_clear(&x_factor);
    bi_clear(&y_factor);
    bi_clear(&mixed);
    bi_clear(&factor);
    bi_clear(&folded);
    return ok;
}

/* Python `_finalize`. `bit_length` is the message length in bits. */
static int finalize_state(BigInt *state, uint64_t bit_length, size_t block_size)
{
    BigInt block;
    BigInt tag;
    BigInt folded;
    int ok = 0;
    bi_init(&block);
    bi_init(&tag);
    bi_init(&folded);
    if (!bi_set_u64(&block, bit_length) || !bi_shl_signed(&block, 64, &block) ||
        !bi_set_u64(&tag, 0xC13FA9A902A6328FULL) || !bi_add_signed(&block, &tag) ||
        !mix_fold(state, &block, block_size, &folded) || !bi_copy(state, &folded)) {
        goto done;
    }
    ok = 1;
done:
    bi_clear(&block);
    bi_clear(&tag);
    bi_clear(&folded);
    return ok;
}

static int digest_bytes_internal(const unsigned char *bytes, size_t length,
                                 size_t block_size, BigInt *result)
{
    size_t offset = 0;
    int first = 1;
    BigInt block;
    Factorials *facts;
    int status = FACTHASH_OK;
    bi_init(&block);
    if (block_size == 0 || block_size > UINT_MAX ||
        (bytes == NULL && length != 0)) {
        return FACTHASH_INVALID_ARGUMENT;
    }
    facts = factorials_global(block_size);
    if (facts == NULL) {
        bi_clear(&block);
        return FACTHASH_ALLOCATION_FAILURE;
    }
    if (length <= block_size) {
        /* One block. Its block digest takes the final mix. */
        if (!block_digest(bytes, length, block_size, facts, result, NULL) ||
            !finalize_state(result, (uint64_t)length * 8, block_size)) {
            status = FACTHASH_ALLOCATION_FAILURE;
        }
        goto cleanup;
    }
    while (offset < length) {
        size_t count = length - offset;
        if (count > block_size) {
            count = block_size;
        }
        if (!block_digest(bytes + offset, count, block_size, facts, &block, NULL) ||
            (first ? !bi_copy(result, &block) : !mix_fold(result, &block, block_size, result))) {
            status = FACTHASH_ALLOCATION_FAILURE;
            goto cleanup;
        }
        first = 0;
        offset += count;
    }
    if (!finalize_state(result, (uint64_t)length * 8, block_size)) {
        status = FACTHASH_ALLOCATION_FAILURE;
    }
cleanup:
    bi_clear(&block);
    return status;
}

static int digest_number_bs(const char *decimal, size_t block_size, char **digest);
static char *digest_file_bs(const char *path, size_t block_size);

static int digest_bytes_bs(const unsigned char *bytes, size_t length,
                           size_t block_size, char **digest)
{
    BigInt result;
    int status;
    if (digest == NULL) {
        return FACTHASH_INVALID_ARGUMENT;
    }
    *digest = NULL;
    bi_init(&result);
    status = digest_bytes_internal(bytes, length, block_size, &result);
    if (status == FACTHASH_OK && !bi_to_hex(&result, digest)) {
        status = FACTHASH_ALLOCATION_FAILURE;
    }
    bi_clear(&result);
    return status;
}

FactHash facthash_new(size_t block_size_bytes)
{
    FactHash h;
    h.block_size_bytes = block_size_bytes == 0 ? BLOCK_SIZE_BYTES : block_size_bytes;
    return h;
}

static size_t block_size_of(const FactHash *h)
{
    return h == NULL ? BLOCK_SIZE_BYTES : h->block_size_bytes;
}

int facthash_digest_bytes_with(const FactHash *h, const unsigned char *bytes,
                               size_t length, char **digest)
{
    return digest_bytes_bs(bytes, length, block_size_of(h), digest);
}

int facthash_digest_string_with(const FactHash *h, const char *message, char **digest)
{
    if (digest == NULL) {
        return FACTHASH_INVALID_ARGUMENT;
    }
    *digest = NULL;
    if (message == NULL) {
        return FACTHASH_INVALID_ARGUMENT;
    }
    return digest_bytes_bs((const unsigned char *)message, strlen(message),
                           block_size_of(h), digest);
}

int facthash_digest_number_with(const FactHash *h, const char *decimal, char **digest)
{
    return digest_number_bs(decimal, block_size_of(h), digest);
}

char *facthash_digest_file_with(const FactHash *h, const char *path)
{
    return digest_file_bs(path, block_size_of(h));
}

int facthash_digest_bytes_with_length(const unsigned char *bytes, size_t length,
                                      char **digest)
{
    return facthash_digest_bytes_with(NULL, bytes, length, digest);
}

int facthash_digest_string(const char *message, char **digest)
{
    return facthash_digest_string_with(NULL, message, digest);
}

int facthash_digest_number(const char *decimal, char **digest)
{
    return facthash_digest_number_with(NULL, decimal, digest);
}

char *facthash_digest_file(const char *path)
{
    return facthash_digest_file_with(NULL, path);
}

static int digest_number_bs(const char *decimal, size_t block_size, char **digest)
{
    BigInt input;
    BigInt kappa;
    Factorials *facts = NULL;
    unsigned char *raw = NULL;
    size_t raw_length = 0;
    char *number_hex = NULL;
    int status = FACTHASH_INVALID_ARGUMENT;
    if (digest == NULL) {
        return FACTHASH_INVALID_ARGUMENT;
    }
    *digest = NULL;
    bi_init(&input);
    bi_init(&kappa);
    if (!bi_from_decimal(&input, decimal)) {
        goto cleanup;
    }
    if (!bi_to_big_endian(&input, &raw, &raw_length)) {
        status = FACTHASH_ALLOCATION_FAILURE;
        goto cleanup;
    }
    if (raw_length == 0) {
        raw = (unsigned char *)malloc(1);
        if (raw == NULL) {
            status = FACTHASH_ALLOCATION_FAILURE;
            goto cleanup;
        }
        raw[0] = 0;
        raw_length = 1;
    }
    if (block_size == 0 || block_size > UINT_MAX) {
        goto cleanup;
    }
    facts = factorials_global(block_size);
    if (facts == NULL) {
        status = FACTHASH_ALLOCATION_FAILURE;
        goto cleanup;
    }
    /* A number is one block. Publish that block digest after the final mix. */
    if (!bi_to_hex(&input, &number_hex) ||
        !block_digest(raw, raw_length, block_size, facts, &kappa, number_hex) ||
        !finalize_state(&kappa, (uint64_t)strlen(number_hex) * 4, block_size)) {
        status = FACTHASH_ALLOCATION_FAILURE;
        goto cleanup;
    }
    if (!bi_to_hex(&kappa, digest)) {
        status = FACTHASH_ALLOCATION_FAILURE;
        goto cleanup;
    }
    status = FACTHASH_OK;
cleanup:
    free(raw);
    free(number_hex);
    bi_clear(&input);
    bi_clear(&kappa);
    return status;
}

static char *digest_file_bs(const char *path, size_t block_size)
{
    FILE *file;
    unsigned char *buffer;
    BigInt result;
    Factorials *facts = NULL;
    char *digest = NULL;
    size_t blocks = 0;
    size_t total_bytes = 0;
    int status = FACTHASH_INPUT_ERROR;
    if (path == NULL || block_size == 0 || block_size > UINT_MAX) {
        return NULL;
    }
    file = open_binary_read(path);
    if (file == NULL) {
        return NULL;
    }
    buffer = (unsigned char *)malloc(block_size);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    bi_init(&result);
    facts = factorials_global(block_size);
    if (facts == NULL) {
        status = FACTHASH_ALLOCATION_FAILURE;
        goto cleanup;
    }
    for (;;) {
        size_t count = fread(buffer, 1, block_size, file);
        BigInt block;
        if (count == 0) {
            if (ferror(file)) {
                status = FACTHASH_INPUT_ERROR;
                goto cleanup;
            }
            break;
        }
        bi_init(&block);
        if (!block_digest(buffer, count, block_size, facts, &block, NULL) ||
            (blocks == 0 ? !bi_copy(&result, &block) : !mix_fold(&result, &block, block_size, &result))) {
            bi_clear(&block);
            status = FACTHASH_ALLOCATION_FAILURE;
            goto cleanup;
        }
        blocks += 1;
        total_bytes += count;
        bi_clear(&block);
    }
    /* An empty file has no block, so the value stays 0. Every other file
       takes the final mix. */
    if ((blocks > 0 && !finalize_state(&result, (uint64_t)total_bytes * 8, block_size)) ||
        !bi_to_hex(&result, &digest)) {
        status = FACTHASH_ALLOCATION_FAILURE;
        goto cleanup;
    }
    status = FACTHASH_OK;
cleanup:
    bi_clear(&result);
    free(buffer);
    fclose(file);
    if (status != FACTHASH_OK) {
        free(digest);
        return NULL;
    }
    return digest;
}

void facthash_free(void *memory)
{
    free(memory);
}
