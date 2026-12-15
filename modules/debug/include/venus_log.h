/*
 * venus_log.h
 *
 *  Created on: 2020.10.27
 *      Author: USER
 */

#ifndef INCLUDE_DEBUG_VENUS_LOG_H_
#define INCLUDE_DEBUG_VENUS_LOG_H_

#include <stdint.h>
#include <stdio.h>
#include <xos_timer.h>

extern void logInit(int dbg, uint32_t baudrate);
extern void logDbg(const char* format, ...);
extern void tfp_printf(const char *fmt, ...);

//#define CLOG(fmt, ...)		tfp_printf(fmt"\n", ##__VA_ARGS__)
//#define CLOG(fmt, ...)	logDbg("\e[0;35m[CP]" fmt "\e[0m\n", ##__VA_ARGS__)

#define CLOG_LEVEL_NONE         0
#define CLOG_LEVEL_ERR          1
#define CLOG_LEVEL_WRN          2
#define CLOG_LEVEL_INF          3
#define CLOG_LEVEL_DBG          4
#define CLOG_LEVEL_VBS          5

#ifndef CLOG_LEVEL
#define CLOG_LEVEL              CLOG_LEVEL_DBG
#endif

#define CLOG(fmt, ...)          logDbg(fmt, ##__VA_ARGS__)
#define TRACE(fmt, ...)         tfp_printf(fmt "\n", ##__VA_ARGS__)
#define CLOG_(lvl, fmt, ...)    \
    do {                        \
        if (CLOG_LEVEL >= lvl)  \
            CLOG(fmt, (uint32_t)xos_cycles_to_msecs(xos_get_system_cycles()), ##__VA_ARGS__); \
    } while(0)
#define CLOGE(fmt, ...)         CLOG_(CLOG_LEVEL_ERR, "[C/E:%d]\e[0;31m" fmt "\e[0m\n", ##__VA_ARGS__)
#define CLOGW(fmt, ...)         CLOG_(CLOG_LEVEL_WRN, "[C/W:%d]\e[0;35m" fmt "\e[0m\n", ##__VA_ARGS__)
#define CLOGI(fmt, ...)         CLOG_(CLOG_LEVEL_INF, "[C/I:%d]\e[0;33m" fmt "\e[0m\n", ##__VA_ARGS__)
#define CLOGD(fmt, ...)         CLOG_(CLOG_LEVEL_DBG, "[C/D:%d]\e[0;34m" fmt "\e[0m\n", ##__VA_ARGS__)
#define CLOGV(fmt, ...)         CLOG_(CLOG_LEVEL_VBS, "[C/V:%d]\e[0;36m" fmt "\e[0m\n", ##__VA_ARGS__)

#endif /* INCLUDE_DEBUG_VENUS_LOG_H_ */
