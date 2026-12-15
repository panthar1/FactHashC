/*
 * Focused regression tests for FactHashC.c.
 * Copyright 2011-2026 Bobby Kramer
 * Licensed under the Apache License, Version 2.0; see LICENSE and NOTICE.
 *
 * Build: cl /W4 /TC FactHash.c FactHash_Tests.c
 * Differential-vector mode: FactHash_Tests.exe --vectors
 *   Input lines: B <byte-hex-or-dash>
 *                N <decimal-number>
 *   Output: one lower-case digest per input line.
 * File mode: FactHash_Tests.exe --file <path>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FactHash.h"

static int failures;
static int tests;

static char *next_token(char **cursor)
{
    char *start;
    while (**cursor == ' ' || **cursor == '\t') {
        ++*cursor;
    }
    if (**cursor == '\0') {
        return NULL;
    }
    start = *cursor;
    while (**cursor != '\0' && **cursor != ' ' && **cursor != '\t') {
        ++*cursor;
    }
    if (**cursor != '\0') {
        *(*cursor)++ = '\0';
    }
    return start;
}

static void check_digest(const char *name, const unsigned char *bytes, size_t length,
                         size_t expected_length, const char *expected_prefix,
                         const char *expected_suffix)
{
    char *actual = NULL;
    int status = facthash_digest_bytes_with_length(bytes, length, &actual);
    ++tests;
    if (status != 0 || actual == NULL || strlen(actual) != expected_length ||
        strncmp(actual, expected_prefix, 32) != 0 ||
        strcmp(actual + strlen(actual) - 32, expected_suffix) != 0) {
        fprintf(stderr, "FAIL %s: status=%d expected-length=%zu actual=%s\n",
                name, status, expected_length, actual == NULL ? "(null)" : actual);
        ++failures;
    }
    facthash_free(actual);
}

static int parse_hex_digit(char character, unsigned char *value)
{
    if (character >= '0' && character <= '9') {
        *value = (unsigned char)(character - '0');
    } else if (character >= 'a' && character <= 'f') {
        *value = (unsigned char)(character - 'a' + 10);
    } else if (character >= 'A' && character <= 'F') {
        *value = (unsigned char)(character - 'A' + 10);
    } else {
        return 0;
    }
    return 1;
}

static int decode_hex(const char *text, unsigned char **bytes, size_t *length)
{
    size_t i;
    size_t digits = strlen(text);
    size_t byte_count;
    unsigned char *buffer;
    if (strcmp(text, "-") == 0) {
        *bytes = NULL;
        *length = 0;
        return 1;
    }
    if ((digits & 1U) != 0) {
        return 0;
    }
    byte_count = digits / 2;
    buffer = (unsigned char *)malloc(byte_count == 0 ? 1 : byte_count);
    if (buffer == NULL) {
        return 0;
    }
    for (i = 0; i < byte_count; ++i) {
        unsigned char high;
        unsigned char low;
        if (!parse_hex_digit(text[i * 2], &high) ||
            !parse_hex_digit(text[i * 2 + 1], &low)) {
            free(buffer);
            return 0;
        }
        buffer[i] = (unsigned char)((high << 4) | low);
    }
    *bytes = buffer;
    *length = digits / 2;
    return 1;
}

static int run_vectors(void)
{
    const size_t line_capacity = 262144;
    char *line = (char *)malloc(line_capacity);
    int result_status = 0;
    if (line == NULL) {
        return 1;
    }
    while (fgets(line, (int)line_capacity, stdin) != NULL) {
        char *cursor = line;
        char *kind_token;
        char *argument;
        char *digest = NULL;
        int kind;
        int status;
        line[strcspn(line, "\r\n")] = '\0';
        kind_token = next_token(&cursor);
        argument = next_token(&cursor);
        if (kind_token == NULL || argument == NULL ||
            kind_token[1] != '\0' || next_token(&cursor) != NULL) {
            puts("ERROR");
            continue;
        }
        kind = (unsigned char)kind_token[0];
        if (kind == 'N') {
            status = facthash_digest_number(argument, &digest);
        } else if (kind == 'B') {
            unsigned char *bytes = NULL;
            size_t length = 0;
            if (!decode_hex(argument, &bytes, &length)) {
                puts("ERROR");
                continue;
            }
            status = facthash_digest_bytes_with_length(bytes, length, &digest);
            free(bytes);
        } else {
            puts("ERROR");
            continue;
        }
        if (status != 0 || digest == NULL) {
            printf("ERROR %d\n", status);
        } else {
            puts(digest);
        }
        facthash_free(digest);
    }
    if (ferror(stdin)) {
        result_status = 1;
    }
    free(line);
    return result_status;
}

static void test_number(const char *name, const char *number,
                        size_t expected_length, const char *expected_prefix,
                        const char *expected_suffix)
{
    char *actual = NULL;
    int status = facthash_digest_number(number, &actual);
    ++tests;
    if (status != 0 || actual == NULL || strlen(actual) != expected_length ||
        strncmp(actual, expected_prefix, 32) != 0 ||
        strcmp(actual + strlen(actual) - 32, expected_suffix) != 0) {
        fprintf(stderr, "FAIL %s: status=%d expected-length=%zu actual=%s\n",
                name, status, expected_length, actual == NULL ? "(null)" : actual);
        ++failures;
    }
    facthash_free(actual);
}

static void test_rejected_inputs(void)
{
    char *digest = NULL;
    int status;
    ++tests;
    status = facthash_digest_bytes_with_length(NULL, 1, &digest);
    if (status == 0 || digest != NULL) {
        fprintf(stderr, "FAIL zero block size was not rejected\n");
        ++failures;
    }
    ++tests;
    status = facthash_digest_number("-1", &digest);
    if (status == 0 || digest != NULL) {
        fprintf(stderr, "FAIL negative numeric input was not rejected\n");
        ++failures;
        facthash_free(digest);
    }
}

static void test_unique_byte_domain(void)
{
    char *seen[257] = { NULL };
    size_t i;
    int ok = 1;
    for (i = 0; i < 257; ++i) {
        unsigned char byte = (unsigned char)(i - (i != 0));
        const unsigned char *input = i == 0 ? NULL : &byte;
        size_t length = i == 0 ? 0 : 1;
        size_t j;
        if (facthash_digest_bytes_with_length(input, length, &seen[i]) != 0 ||
            seen[i] == NULL) {
            ok = 0;
            break;
        }
        for (j = 0; j < i; ++j) {
            if (strcmp(seen[i], seen[j]) == 0) {
                fprintf(stderr, "FAIL byte-domain collision at indices %zu and %zu\n",
                        j, i);
                ok = 0;
                break;
            }
        }
        if (!ok) {
            break;
        }
    }
    ++tests;
    if (!ok) {
        if (i < 257 && seen[i] == NULL) {
            fprintf(stderr, "FAIL hashing one-byte domain entry %zu\n", i);
        }
        ++failures;
    }
    for (i = 0; i < 257; ++i) {
        facthash_free(seen[i]);
    }
}

static void test_unique_numeric_domain(void)
{
    char *seen[256] = { NULL };
    unsigned int number;
    int ok = 1;
    for (number = 1; number <= 256; ++number) {
        char decimal[4];
        size_t j;
        if (snprintf(decimal, sizeof(decimal), "%u", number) < 0 ||
            facthash_digest_number(decimal, &seen[number - 1]) != 0 ||
            seen[number - 1] == NULL) {
            ok = 0;
            break;
        }
        for (j = 0; j + 1 < number; ++j) {
            if (strcmp(seen[number - 1], seen[j]) == 0) {
                fprintf(stderr, "FAIL numeric-domain collision at %u and %zu\n",
                        number, j + 1);
                ok = 0;
                break;
            }
        }
        if (!ok) {
            break;
        }
    }
    ++tests;
    if (!ok) {
        if (number <= 256 && seen[number - 1] == NULL) {
            fprintf(stderr, "FAIL hashing numeric domain entry %u\n", number);
        }
        ++failures;
    }
    for (number = 0; number < 256; ++number) {
        facthash_free(seen[number]);
    }
}

/* Published digest is H = κ ⊕ tile, not hex(M). */
static void test_digest_ne_message_hex(void)
{
    unsigned int b;
    int ok = 1;
    for (b = 0; b < 256; ++b) {
        unsigned char byte = (unsigned char)b;
        char *digest = NULL;
        char msg_hex[3];
        if (snprintf(msg_hex, sizeof(msg_hex), "%02x", b) < 0 ||
            facthash_digest_bytes_with_length(&byte, 1, &digest) != 0 ||
            digest == NULL) {
            ok = 0;
            break;
        }
        /* Digest must not equal the raw message hex (two digits). */
        if (strcmp(digest, msg_hex) == 0) {
            fprintf(stderr, "FAIL digest equals message hex for byte 0x%02x\n", b);
            ok = 0;
            facthash_free(digest);
            break;
        }
        facthash_free(digest);
    }
    ++tests;
    if (!ok) {
        ++failures;
    }
}

/*
 * XOR structural smoke (API-level): L=1 < B=256 ⇒ κ even; odd a⊕b with equal
 * even κ width cannot collide (parity sieve).  Known Lean certificate pair
 * (50, 203) must have distinct published digests.
 */
static void test_xor_parity_distinct(void)
{
    static const unsigned char a = 50;
    static const unsigned char b = 203;
    char *da = NULL;
    char *db = NULL;
    int ok = 1;
    ++tests;
    if (facthash_digest_bytes_with_length(&a, 1, &da) != 0 || da == NULL ||
        facthash_digest_bytes_with_length(&b, 1, &db) != 0 || db == NULL ||
        strcmp(da, db) == 0) {
        fprintf(stderr, "FAIL XOR parity pair 50/203: digests missing or equal\n");
        ok = 0;
        ++failures;
    }
    facthash_free(da);
    facthash_free(db);
    (void)ok;
}

/* Empty message and single 0x00 are distinct inputs under C8; digests must differ. */
static void test_xor_empty_ne_zero_byte(void)
{
    unsigned char zero = 0;
    char *d_empty = NULL;
    char *d_zero = NULL;
    ++tests;
    if (facthash_digest_bytes_with_length(NULL, 0, &d_empty) != 0 || d_empty == NULL ||
        facthash_digest_bytes_with_length(&zero, 1, &d_zero) != 0 || d_zero == NULL ||
        strcmp(d_empty, d_zero) == 0) {
        fprintf(stderr, "FAIL empty digest equals 0x00 digest\n");
        ++failures;
    }
    facthash_free(d_empty);
    facthash_free(d_zero);
}

int main(int argc, char **argv)
{
    static const unsigned char hello[] = "hello";
    static const unsigned char embedded_nul[] = { 0x00, 0x41, 0x00, 0xff };
    static const unsigned char multi_block[] = "HELLO WORLD!!!!";
    if (argc == 2 && strcmp(argv[1], "--vectors") == 0) {
        return run_vectors();
    }
    if (argc == 3 && strcmp(argv[1], "--file") == 0) {
        char *digest = facthash_digest_file(argv[2]);
        if (digest == NULL) {
            return 1;
        }
        puts(digest);
        facthash_free(digest);
        return 0;
    }

    /* Golden edges were generated by the maintained Python version at B=256. */
    check_digest("hello", hello, sizeof(hello) - 1, 1035,
                 "133adfb45d3ef48c3804b5d08b0b626b",
                 "5cde8459874699c9fae12cd5564bc8d4");
    check_digest("empty string", NULL, 0, 1015,
                 "98f410d7c61d443229f103a90ffc2f9f",
                 "1dbffe70ece4b988cce1269f32ebb6a2");
    check_digest("embedded NUL/block", embedded_nul, sizeof(embedded_nul), 1017,
                 "36c245c72f427765db463278e4f6623d",
                 "7638ecc5c8fcefb910a87c2ae6386ab2");
    check_digest("multi-block/string", multi_block, sizeof(multi_block) - 1, 1053,
                 "d87f144861193085ae1048a0a115cb10",
                 "6ff5f09d2fcf61436bd9874faa13a963");
    test_number("number 6912", "6912", 1024,
                "2260cc7f8b3d44a546e97ac926a5d5c4",
                "5971be811e275dfcef95a7331b8b1422");
    test_number("zero number", "0", 1009,
                "6d77dbb682a14ffc4060711aa90316fd",
                "6118790958714eb3327f5b1d7bb8ce84");
    test_rejected_inputs();
    test_unique_byte_domain();
    test_unique_numeric_domain();
    test_digest_ne_message_hex();
    test_xor_parity_distinct();
    test_xor_empty_ne_zero_byte();
    if (failures != 0) {
        fprintf(stderr, "%d/%d tests failed\n", failures, tests);
        return 1;
    }
    printf("%d tests passed\n", tests);
    return 0;
}
