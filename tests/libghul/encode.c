/*
 * Checks libghul's UTF-8 encoder, which copies runs of ASCII several code
 * units at a time, against one that takes a code unit at a time. Each code
 * unit that is encoded differently is put at every place in texts of every
 * length around the size of a copy, and each text is encoded whole and split
 * in two at every place. Built with libghul/src/text.c.
 */

#include "../../libghul/src/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LONGEST 35
#define UNWRITTEN 0x5A

/* What text.c calls elsewhere in libghul and in the program. */
void $libghul_fail(const char *message) {
    fputs(message, stderr);
    exit(2);
}

void *$ghul_make_string(const uint16_t *chars, int32_t length) {
    (void)chars;
    (void)length;
    return NULL;
}

static size_t expected_put(char *out, uint32_t c) {
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }

    int extra = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    static const int leads[] = {0, 0xC0, 0xE0, 0xF0};

    out[0] = (char)(leads[extra] | (c >> (6 * extra)));

    for (int i = 1; i <= extra; i++) {
        out[i] = (char)(0x80 | ((c >> (6 * (extra - i))) & 0x3F));
    }

    return (size_t)extra + 1;
}

/* A high surrogate at the end is left out, and answered in `left`. */
static size_t expected_encode(const uint16_t *chars, int length, char *out, uint16_t *left) {
    size_t written = 0;
    *left = 0;

    for (int i = 0; i < length; i++) {
        uint32_t c = chars[i];

        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 == length) {
                *left = (uint16_t)c;
                break;
            }

            uint32_t low = chars[i + 1];

            if (low >= 0xDC00 && low <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i++;
            } else {
                c = 0xFFFD;
            }
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            c = 0xFFFD;
        }

        written += expected_put(out + written, c);
    }

    return written;
}

static void check(const uint16_t *chars, int length) {
    char expected[LONGEST * 3];
    uint16_t expected_left;
    size_t expected_size = expected_encode(chars, length, expected, &expected_left);

    for (int split = 0; split <= length; split++) {
        /* A replacement for a surrogate the first call left is written by
           the second, over and above its own code units. */
        char out[LONGEST * 3 + 8];
        uint16_t pending = 0;

        memset(out, UNWRITTEN, sizeof out);

        size_t first = $libghul_utf8_encode(chars, split, out, &pending);

        for (size_t i = (size_t)split * 3; i < sizeof out; i++) {
            if (out[i] != UNWRITTEN) {
                printf("%d code units wrote past their room\n", split);
                exit(1);
            }
        }

        size_t size = first + $libghul_utf8_encode(chars + split, length - split, out + first, &pending);

        if (size != expected_size || memcmp(out, expected, size) != 0 || pending != expected_left) {
            printf("wrong for %d code units split at %d:", length, split);

            for (int i = 0; i < length; i++) {
                printf(" %04X", chars[i]);
            }

            printf("\n");
            exit(1);
        }
    }
}

int main(void) {
    static const uint16_t special[] = {
        0x0000, 0x007F, 0x0080, 0x00FF, 0x0100, 0x07FF, 0x0800, 0x8000, 0x8041,
        0xD7FF, 0xD800, 0xDBFF, 0xDC00, 0xDFFF, 0xE000, 0xFF41, 0xFFFF,
    };
    const int specials = sizeof special / sizeof special[0];

    for (int length = 0; length <= LONGEST; length++) {
        uint16_t chars[LONGEST] = {0};

        for (int i = 0; i < length; i++) {
            chars[i] = (uint16_t)(' ' + i);
        }

        check(chars, length);

        for (int at = 0; at < length; at++) {
            for (int a = 0; a < specials; a++) {
                chars[at] = special[a];
                check(chars, length);

                /* Two together, which makes the surrogate pairs. */
                for (int b = 0; b < specials && at + 1 < length; b++) {
                    chars[at + 1] = special[b];
                    check(chars, length);
                }

                if (at + 1 < length) {
                    chars[at + 1] = (uint16_t)(' ' + at + 1);
                }
            }

            chars[at] = (uint16_t)(' ' + at);
        }
    }

    return 0;
}
