// Proxima: nearbyintf as rintf (no floating-point exception flags here), as nearbyint.c
#include <math.h>
float nearbyintf(float x) { return rintf(x); }
