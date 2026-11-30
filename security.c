#define _POSIX_C_SOURCE 200809L
#include "security.h"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

#define SALT_BYTES 16
#define HASH_BYTES 32
#define ITERATIONS 180000

static void to_hex(const unsigned char *src, size_t length, char *dest)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < length; ++i) {
        dest[i * 2] = digits[src[i] >> 4];
        dest[i * 2 + 1] = digits[src[i] & 15];
    }
    dest[length * 2] = '\0';
}

static int from_hex(const char *src, unsigned char *dest, size_t length)
{
    if (strlen(src) != length * 2) return 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned int value;
        if (sscanf(src + i * 2, "%2x", &value) != 1) return 0;
        dest[i] = (unsigned char)value;
    }
    return 1;
}

static int derive(const char *password, const unsigned char *salt,
                  unsigned char *output)
{
    return PKCS5_PBKDF2_HMAC(password, (int)strlen(password), salt,
                             SALT_BYTES, ITERATIONS, EVP_sha256(),
                             HASH_BYTES, output) == 1;
}

int password_hash(const char *password, char *salt_hex, char *hash_hex)
{
    unsigned char salt[SALT_BYTES], hash[HASH_BYTES];
    if (RAND_bytes(salt, sizeof salt) != 1 || !derive(password, salt, hash))
        return 0;
    to_hex(salt, sizeof salt, salt_hex);
    to_hex(hash, sizeof hash, hash_hex);
    return 1;
}

int password_check(const char *password, const char *salt_hex,
                   const char *hash_hex)
{
    unsigned char salt[SALT_BYTES], expected[HASH_BYTES], actual[HASH_BYTES];
    if (!from_hex(salt_hex, salt, sizeof salt) ||
        !from_hex(hash_hex, expected, sizeof expected) ||
        !derive(password, salt, actual)) return 0;
    return CRYPTO_memcmp(expected, actual, sizeof actual) == 0;
}
