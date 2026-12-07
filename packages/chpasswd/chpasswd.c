/*
 * chpasswd - set passwords from stdin, one "user:password" per line.
 *
 * Miniposix has no PAM and no shadow-utils, but the installer needs a
 * non-interactive way to set a root or user password. Passwords are hashed
 * with crypt(3) using SHA-512 ($6$), which musl implements natively.
 *
 * With -e, the password field is taken as an already encrypted hash.
 */
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* musl declares crypt() in <unistd.h> but glibc only does so via <crypt.h>.
 * An identical prototype here keeps the file buildable on either libc. */
char *crypt(const char *key, const char *salt);

#ifndef SHADOW_FILE
#define SHADOW_FILE "/etc/shadow"
#endif
#define MAX_ENTRIES 64
#define SALT_LEN 16

static const char salt_chars[] =
    "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

struct entry {
    char *user;
    char *hash;
};

static void die(const char *what)
{
    fprintf(stderr, "chpasswd: %s: %s\n", what, strerror(errno));
    exit(1);
}

static void usage(void)
{
    fprintf(stderr, "usage: chpasswd [-e]\n");
    exit(2);
}

/* Hash a plain-text password with a fresh SHA-512 salt. */
static char *hash_password(const char *password)
{
    unsigned char random_bytes[SALT_LEN];
    char salt[8 + SALT_LEN];
    char *hashed;
    int fd;
    ssize_t got;
    size_t i;

    fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) {
        /* Fall back to a time-seeded salt; a rare event, but never fatal. */
        unsigned long seed = (unsigned long)time(NULL) ^ (unsigned long)getpid();
        for (i = 0; i < SALT_LEN; i++) {
            seed = seed * 1103515245UL + 12345UL;
            random_bytes[i] = (unsigned char)(seed >> 16);
        }
    } else {
        got = read(fd, random_bytes, sizeof random_bytes);
        close(fd);
        if (got != (ssize_t)sizeof random_bytes)
            memset(random_bytes, 0x5a, sizeof random_bytes);
    }

    memcpy(salt, "$6$", 3);
    for (i = 0; i < SALT_LEN; i++)
        salt[3 + i] = salt_chars[random_bytes[i] % (sizeof salt_chars - 1)];
    salt[3 + SALT_LEN] = '$';
    salt[4 + SALT_LEN] = '\0';

    hashed = crypt(password, salt);
    if (hashed == NULL || hashed[0] == '\0')
        die("crypt");

    hashed = strdup(hashed);
    if (hashed == NULL)
        die("strdup");
    return hashed;
}

/* Read one credential list from stdin. Returns the number of entries. */
static int read_entries(struct entry *entries)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int count = 0;

    while ((len = getline(&line, &cap, stdin)) != -1) {
        char *sep;
        char *user;
        char *password;

        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0)
            continue;

        sep = strchr(line, ':');
        if (sep == NULL) {
            fprintf(stderr, "chpasswd: ignoring malformed line\n");
            continue;
        }
        if (count >= MAX_ENTRIES) {
            fprintf(stderr, "chpasswd: too many entries (max %d)\n", MAX_ENTRIES);
            exit(1);
        }
        *sep = '\0';
        user = strdup(line);
        password = sep + 1;
        if (user == NULL)
            die("strdup");
        entries[count].user = user;
        entries[count].hash = NULL;
        /* Hashing is done by the caller: it needs to know about -e. */
        entries[count].hash = strdup(password);
        if (entries[count].hash == NULL)
            die("strdup");
        count++;
    }
    free(line);
    return count;
}

static int write_shadow(const struct entry *entries, int count)
{
    char tmp_path[sizeof SHADOW_FILE + 32];
    const char *path = SHADOW_FILE;
    FILE *in;
    FILE *out;
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int replaced = 0;
    int found[MAX_ENTRIES];
    int i;

    for (i = 0; i < count; i++)
        found[i] = 0;

    in = fopen(path, "r");
    if (in == NULL)
        die("cannot open " SHADOW_FILE);

    snprintf(tmp_path, sizeof tmp_path, SHADOW_FILE ".new.%ld", (long)getpid());
    out = fopen(tmp_path, "w");
    if (out == NULL) {
        fclose(in);
        die("cannot create temporary shadow file");
    }
    if (fchmod(fileno(out), 0600) != 0)
        die("fchmod");
    if (fchown(fileno(out), 0, 0) != 0 && errno != EPERM)
        die("fchown");

    while ((len = getline(&line, &cap, in)) != -1) {
        char *sep;
        char *second;
        int matched = -1;

        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';

        sep = strchr(line, ':');
        if (sep != NULL) {
            size_t user_len = (size_t)(sep - line);
            for (i = 0; i < count; i++) {
                if (strlen(entries[i].user) == user_len &&
                    strncmp(entries[i].user, line, user_len) == 0) {
                    matched = i;
                    break;
                }
            }
        }

        if (matched < 0) {
            fprintf(out, "%s\n", line);
            continue;
        }

        second = sep[1] != '\0' ? strchr(sep + 1, ':') : NULL;
        if (second != NULL)
            fprintf(out, "%.*s:%s%s\n", (int)(sep - line), line,
                    entries[matched].hash, second);
        else
            fprintf(out, "%.*s:%s:0:0:99999:7:::\n", (int)(sep - line), line,
                    entries[matched].hash);
        found[matched] = 1;
        replaced++;
    }
    free(line);
    fclose(in);

    for (i = 0; i < count; i++) {
        if (!found[i])
            fprintf(stderr, "chpasswd: unknown user: %s\n", entries[i].user);
    }

    if (fflush(out) != 0) {
        fclose(out);
        unlink(tmp_path);
        die("write");
    }
    if (fclose(out) != 0) {
        unlink(tmp_path);
        die("close");
    }

    if (replaced != count) {
        unlink(tmp_path);
        errno = ENOENT;
        fprintf(stderr, "chpasswd: no password was changed\n");
        exit(1);
    }

    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        die("rename");
    }
    return replaced;
}

int main(int argc, char **argv)
{
    struct entry entries[MAX_ENTRIES];
    int encrypted = 0;
    int count;
    int opt;
    int i;

    while ((opt = getopt(argc, argv, "e")) != -1) {
        switch (opt) {
        case 'e':
            encrypted = 1;
            break;
        default:
            usage();
        }
    }
    if (optind != argc)
        usage();

    count = read_entries(entries);
    if (count == 0) {
        fprintf(stderr, "chpasswd: no credentials on stdin\n");
        return 2;
    }

    for (i = 0; i < count; i++) {
        char *plain = entries[i].hash;
        /* An empty field means "no password": keep the shadow entry empty. */
        if (!encrypted && plain[0] != '\0') {
            entries[i].hash = hash_password(plain);
            free(plain);
        }
    }

    write_shadow(entries, count);

    for (i = 0; i < count; i++) {
        free(entries[i].user);
        free(entries[i].hash);
    }
    return 0;
}
