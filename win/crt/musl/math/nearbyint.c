/* Proxima msvcrt: no fenv here, so nearbyint is rint (musl original needs fenv.h). */
#include <math.h>
double nearbyint(double x) { return rint(x); }
