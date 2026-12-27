/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#include <stdio.h>
#include "tape.c"

int main(void)
{
    for (unsigned setting = 0; setting < 256; ++setting) {
        unsigned ms[2] = { 5U + setting * 395U / 255U, 40U + setting * 1460U / 255U };
        for (unsigned type = 0; type < 2; ++type) {
            uint32_t divisor = ms[type] * TAPE_RATE / 1000U;
            uint32_t inverse = (uint32_t)((UINT64_C(1) << 32) / divisor);
            uint32_t q = 94548U / divisor, rem = 94548U % divisor;
            uint32_t end = divisor * (type ? 5U : 12U);
            for (uint32_t age = 0; age < end; ++age) {
                uint32_t expected = (uint32_t)((uint64_t)age * 94548U / divisor);
                uint32_t got = synth_envelope_exponent(age, divisor, inverse, q, rem);
                if (got != expected) {
                    fprintf(stderr, "envelope mismatch: setting %u, type %u, age %u\n", setting, type, age);
                    return 1;
                }
            }
        }
    }
    puts("synth envelope arithmetic: passed");
    return 0;
}
