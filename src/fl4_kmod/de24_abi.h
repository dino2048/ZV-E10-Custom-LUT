/* Shared syscall ABI between ZV-E10-Custom-LUT userspace (libzvc_preload)
 * and zvc_fl4.ko hardware Double Exposure engine (de24_engine.c).
 */
#ifndef ZVC_DE24_ABI_H
#define ZVC_DE24_ABI_H

#define ZVC_FD_DE24_HOOK   0x7E60u  /* write(0x7E60, MPR::StillInfo*, 0x100) */
#define ZVC_FD_DE24_CTRL   0x7E61u  /* write(0x7E61, (void*)arg, cmd)        */

#define DE24_CMD_GET_STATE 0u       /* returns state bitmask                 */
#define DE24_CMD_START     1u       /* arm double exposure (on-demand alloc) */
#define DE24_CMD_CANCEL    2u       /* disarm & free all buffers             */
#define DE24_CMD_SET_MODE  3u       /* arg = 0..6 (SA6 blend mode)           */
#define DE24_CMD_SET_CONT   4u      /* arg = 0 (single) / 1 (continuous)     */
#define DE24_CMD_GET_WS_SEQ 5u      /* returns monotonic WriteStill counter  */
#define DE24_CMD_GET_RC_DROPS 6u    /* returns early-callback drop count     */

#define DE24_ST_ARMED      (1u << 0)
#define DE24_ST_SHOT1      (1u << 1)
#define DE24_ST_MODE_SHIFT 4u
#define DE24_ST_MODE_MASK  (0xFu << 4)
#define DE24_ST_CONT       (1u << 8)
#define DE24_ST_BUSY       (1u << 9)
#define DE24_ST_RC_DROP    (1u << 10)

/* Official Sony SA6 MLE blend modes (sa_mle_v5.bin) */
#define DE24_MODE_ADD         0u
#define DE24_MODE_MEAN        1u
#define DE24_MODE_LIGHTEN     2u
#define DE24_MODE_DARKEN      3u
#define DE24_MODE_SCREEN      4u
#define DE24_MODE_MULTIPLY    5u
#define DE24_MODE_WEIGHT_MEAN 6u
#define DE24_MODE_COUNT       7u

#endif /* ZVC_DE24_ABI_H */
