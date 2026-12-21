/* Additional GNU ARM math aliases needed only by the legacy SD cores. */
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <string.h>

#define UNARY(t, fn) t __##fn##_finite(t x) { return fn(x); }
#define BINARY(t, fn) t __##fn##_finite(t x, t y) { return fn(x, y); }

UNARY(double, acos)
UNARY(float, acosf)
UNARY(double, asin)
UNARY(float, asinf)
UNARY(double, cosh)
UNARY(float, exp2f)
UNARY(float, expf)
UNARY(double, log10)
UNARY(float, log10f)
UNARY(double, log2)
UNARY(float, logf)
UNARY(double, sinh)
UNARY(double, sqrt)
BINARY(double, atan2)
BINARY(float, atan2f)
BINARY(double, fmod)
BINARY(float, fmodf)

FILE *freopen64(const char *path, const char *mode, FILE *stream)
{
    return freopen(path, mode, stream);
}
FILE *tmpfile64(void) { return tmpfile(); }
char *__strtok_r(char *s, const char *sep, char **state) { return strtok_r(s, sep, state); }
