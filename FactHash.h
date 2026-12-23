#ifndef FACTHASH_H
#define FACTHASH_H

#include <stddef.h>

int facthash_digest_bytes_with_length(const unsigned char *bytes, size_t length,
                                      char **digest);
#define facthash_digest_bytes(bytes, digest) \
    facthash_digest_bytes_with_length((bytes), sizeof(bytes), (digest))

int facthash_digest_string(const char *message, char **digest);
int facthash_digest_number(const char *decimal, char **digest);
char *facthash_digest_file(const char *path);

/*
 * Python: h = FactHash(block_size_bytes=n).  facthash_new(0) uses the default
 * block size, like Python's None.  The functions above use the default; the
 * _with forms use h (NULL also means the default).
 */
typedef struct {
    size_t block_size_bytes;
} FactHash;

FactHash facthash_new(size_t block_size_bytes);
int facthash_digest_bytes_with(const FactHash *h, const unsigned char *bytes,
                               size_t length, char **digest);
int facthash_digest_string_with(const FactHash *h, const char *message, char **digest);
int facthash_digest_number_with(const FactHash *h, const char *decimal, char **digest);
char *facthash_digest_file_with(const FactHash *h, const char *path);
void facthash_free(void *memory);

#endif