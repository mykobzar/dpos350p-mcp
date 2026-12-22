/* R4-d, PC check only: size of skew_cal_t — ctypes layout check (skc_test.py). */
#include "../skew_cal.h"
unsigned skc_sizeof(void) { return sizeof(skew_cal_t); }
