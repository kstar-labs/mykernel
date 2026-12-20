/* Compile the ks single-header implementation with the host shim. */
#define KS_PROVIDE_STRING 1
#include "ks_shim.h"
#define KS_IMPLEMENTATION
#include "ks.h"
