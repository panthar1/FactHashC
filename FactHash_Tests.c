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

/* facthash_new(B): "hello" (multi-block) and 256^B - 1 match Python FactHash(block_size_bytes=B). */
static void test_block_size(size_t block_size, const char *expected_hello,
                            const char *number, const char *expected_number)
{
    FactHash h = facthash_new(block_size);
    char *hello = NULL;
    char *num = NULL;
    ++tests;
    if (facthash_digest_string_with(&h, "hello", &hello) != 0 || hello == NULL ||
        strcmp(hello, expected_hello) != 0 ||
        facthash_digest_number_with(&h, number, &num) != 0 || num == NULL ||
        strcmp(num, expected_number) != 0) {
        fprintf(stderr, "FAIL block size %zu: hello=%s number=%s\n", block_size,
                hello == NULL ? "(null)" : hello, num == NULL ? "(null)" : num);
        ++failures;
    }
    facthash_free(hello);
    facthash_free(num);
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

/* Published digest is H = Fin(κ ⊕ tile), not hex(M). */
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
                 "e2ec885fde34eb52dd5165ecaad72963",
                 "9d1dde349f3e59ceb75c13cfefb9697d");
    check_digest("empty string", NULL, 0, 1024,
                 "8049dfeef71d6aa077c2d4ed8ef2ce36",
                 "9033ad898a78eb4131edb69ea5d91bf6");
    check_digest("embedded NUL/block", embedded_nul, sizeof(embedded_nul), 1024,
                 "ee12d0cd897049368f166bfb71eae046",
                 "be3229e184ff3a1d03ad30ea967dcb76");
    check_digest("multi-block/string", multi_block, sizeof(multi_block) - 1, 1053,
                 "fee6044c8b48fb8285e3845143b19382",
                 "408d41f4e3b2464a443865b8027af7cd");
    test_number("number 6912", "6912", 1024,
                "dcc58746b0efbbc1f59ed7ba9057fbfe",
                "090eab0941c96237d687685d26660e43");
    test_number("zero number", "0", 1024,
                "28be1ca2bff8b55b72e452d9b4b0e504",
                "fc2f0fad07d0123374ab47b2ca9df55d");
    test_block_size(1, "19165474c835f74c4a", "255", "81ade8314577b4c18");
    test_block_size(2, "36e357365d9cf3865a", "65535", "ccc0c23baaaf3ab0d");
    test_block_size(3, "1c516858f50816f7000e", "16777215", "3c8a4aea8619efefc867e");
    test_rejected_inputs();
    test_unique_byte_domain();
    test_unique_numeric_domain();
    test_digest_ne_message_hex();
    test_xor_empty_ne_zero_byte();
    if (failures != 0) {
        fprintf(stderr, "%d/%d tests failed\n", failures, tests);
        return 1;
    }
    printf("%d tests passed\n", tests);
    return 0;
}
