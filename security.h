#ifndef SECURITY_H
#define SECURITY_H
int password_hash(const char *password, char *salt_hex, char *hash_hex);
int password_check(const char *password, const char *salt_hex, const char *hash_hex);
#endif
