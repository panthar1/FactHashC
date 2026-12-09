/*
 * FactHash usage examples translated from test.py.
 * Copyright 2011-2026 Bobby Kramer
 * Licensed under the Apache License, Version 2.0; see LICENSE and NOTICE.
 *
 * Build: cl /W4 /TC FactHash.c test.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FactHash.h"

static void report_digest(const char *description, const char *digest)
{
    printf("%s\n", description);
    printf("%zu Bit hash returned below:\n", strlen(digest) * 4);
    printf("%s\n", digest);
}

static int example_string(void)
{
    static const char message[] = "This is a test str!";
    char *digest = NULL;
    int status = facthash_digest_string(message, &digest);
    if (status != 0) {
        fprintf(stderr, "Unable to hash example string (error %d).\n", status);
        return 1;
    }
    report_digest("string 'This is a test str!'", digest);
    facthash_free(digest);
    return 0;
}

static int example_number(void)
{
    char *digest = NULL;
    int status = facthash_digest_number("6912", &digest);
    if (status != 0) {
        fprintf(stderr, "Unable to hash example number (error %d).\n", status);
        return 1;
    }
    printf("number 6912\n");
    printf("%zu Bit hash returned below:\n", strlen(digest) * 4);
    printf("%s\n", digest);
    facthash_free(digest);
    return 0;
}

static int example_file(void)
{
    const char *path = "README.md";
    char *digest = facthash_digest_file(path);
    if (digest == NULL) {
        fprintf(stderr, "Unable to read or hash file '%s'.\n", path);
        return 1;
    }
    printf("file '%s'\n", path);
    printf("%zu Bit hash returned below:\n", strlen(digest) * 4);
    printf("%s\n", digest);
    facthash_free(digest);
    return 0;
}

static int example_chars(void)
{
    char message[21];
    size_t length;
    printf("chars: 'a'.. (20 times)\n");
    for (length = 1; length <= 20; ++length) {
        char *digest = NULL;
        memset(message, 'a', length);
        message[length] = '\0';
        if (facthash_digest_string(message, &digest) != 0) {
            fprintf(stderr, "Unable to hash repeated-character example.\n");
            return 1;
        }
        puts(digest);
        facthash_free(digest);
    }
    return 0;
}

static int example_nums(void)
{
    unsigned int number;
    puts("nums: 1..20");
    for (number = 1; number <= 20; ++number) {
        char decimal[16];
        char *digest = NULL;
        if (snprintf(decimal, sizeof(decimal), "%u", number) < 0) {
            fprintf(stderr, "Unable to format numeric example %u.\n", number);
            return 1;
        }
        if (facthash_digest_number(decimal, &digest) != 0) {
            fprintf(stderr, "Unable to hash numeric example %u.\n", number);
            return 1;
        }
        printf("%u %s\n", number, digest);
        facthash_free(digest);
    }
    return 0;
}

int main(void)
{
    if (example_string() != 0 ||
        example_number() != 0 ||
        example_file() != 0 ||
        example_chars() != 0 ||
        example_nums() != 0) {
        return 1;
    }
    return 0;
}
