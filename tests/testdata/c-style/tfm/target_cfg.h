/*
 * A stand-in for a TF-M platform's target_cfg.h, so that tests/c_style.py can check the bridge without TF-M.
 */
#ifndef TARGET_CFG_H
#define TARGET_CFG_H

#define NS_DRIVER_STDIO Driver_USART0

#endif
