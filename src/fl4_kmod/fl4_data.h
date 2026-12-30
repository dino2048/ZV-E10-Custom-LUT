#pragma once

#include <stdint.h>

/* Standard 96-point 10-bit Gamma represented on .zvelook's sub0 (FL_SEG: 2,2,3,4,4,4,4,3,3) axis.
 * Blending look->gamma96 against STOCK_GAMMA in publish() therefore stays uniformly on sub0 across
 * all strength10 = 1..10 settings, and zvc_resample_gamma_g0s1() maps it once to Still sub1 with 0 LSB error. */
const uint32_t STOCK_GAMMA[96] = {
    15u, 30u, 47u, 63u, 80u, 97u, 113u, 129u, 145u, 160u, 174u, 188u,
    201u, 214u, 226u, 239u, 250u, 262u, 273u, 285u, 296u, 307u, 318u, 329u,
    340u, 351u, 361u, 372u, 383u, 393u, 403u, 413u, 431u, 448u, 464u, 479u,
    493u, 506u, 518u, 531u, 542u, 554u, 565u, 577u, 588u, 599u, 609u, 620u,
    640u, 658u, 675u, 691u, 706u, 720u, 734u, 746u, 758u, 769u, 779u, 788u,
    797u, 806u, 814u, 821u, 836u, 850u, 864u, 877u, 888u, 898u, 906u, 914u,
    922u, 929u, 936u, 942u, 948u, 953u, 957u, 961u, 972u, 982u, 989u, 996u,
    1003u, 1009u, 1016u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u,
};

const uint32_t FL_SEG[9] = { 2u, 2u, 4u, 3u, 4u, 4u, 3u, 4u, 3u };

const uint32_t ZERO_GRID_1620[405] __attribute__((aligned(16))) = { 0u };
