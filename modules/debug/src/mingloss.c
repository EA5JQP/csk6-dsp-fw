/*
 * uart_print.c
 *
 *  Created on: Sept. 4, 2020
 *
 */
#include "ClockManager.h"

#include "tinyprintf.h"

#include "uart_reg_venus.h"
#include "cmn_iomux_reg_venus.h"
#include "aon_iomux_reg_venus.h"
#include "cmn_sysctrl_reg_venus.h"

#include "venus_cp.h"

#include <stdio.h>
#include <stdarg.h>

static DW_UART_RegDef* UART_Reg = NULL;

static uint32_t
uart_compute_div(uint32_t baudrate, uint32_t clk){
    uint32_t tmp = 16 * baudrate;
    uint32_t div = clk / tmp;
    uint32_t div2 = div + 1;
    int32_t err = clk - div * tmp;
    int32_t err2 = div2 * tmp - clk;
    if (err2 < 0) {
        err2 = err2 * (-1);
    }

    return err > err2 ? div2 : div;
}


//static void stdout_putf(void *unused, char c)
void uart_putf(void *unused, char c)
{
	UART_Reg->REG_THR.all = c;

	while(!UART_Reg->REG_LSR.bit.temt);
}

void uart_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);

    char buf[128];
    int len = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    buf[len] = 0;
    for (int i = 0; i < len; i++)
        uart_putf(NULL, buf[i]);
    va_end(ap);
}

//void logInit(int dbg, uint32_t baudrate){
void log_uart_init(int dbg, uint32_t baudrate) {
    uint32_t uart_clock = 0;
    {
        // uartx tx iomux config
        // enable uartx clock & divider m/n == 1/1
#define IO_MUX        ((CMN_IOMUX_RegDef*) CMN_IOMUX_BASE)
#define AON_IO_MUX    ((AON_IOMUX_RegDef*) AON_IOMUX_BASE)
#define SYSTEM_CLK    ((SYSCFG_RegDef* ) CMN_SYSCTRL_BASE)

#define UART0_TX_IO_MUX_FUNC_SEL               (0x2)
#define UART1_TX_IO_MUX_FUNC_SEL               (0x3)
#define UART2_TX_IO_MUX_FUNC_SEL               (0x3)

        switch (dbg){
        case 0:
            // IO_MUX->REG_PAD_GPIOB_07.bit.PAD_GPIOB_07_FSEL = UART0_TX_IO_MUX_FUNC_SEL;  // UART0 TX @PA3
//            IO_MUX->REG_PAD_GPIOA_09.bit.PAD_GPIOA_09_FSEL = UART0_TX_IO_MUX_FUNC_SEL; // UART0 TX @PA9
//            IO_MUX->REG_PAD_GPIOB_09.bit.PAD_GPIOB_09_FSEL = UART0_TX_IO_MUX_FUNC_SEL; // UART0 TX @PB9

            IO_MUX->REG_PAD_GPIOB_10.bit.PAD_GPIOB_10_FSEL = UART0_TX_IO_MUX_FUNC_SEL;  // UART0 TX @PA3
            IO_MUX->REG_PAD_GPIOB_11.bit.PAD_GPIOB_11_FSEL = UART0_TX_IO_MUX_FUNC_SEL;  // UART0 TX @PA3

            SYSTEM_CLK->REG_UART_SDIO_CLK.bit.ENA_UART0_CLK = 0x1;
            UART_Reg = (DW_UART_RegDef*)UART0_BASE;
            uart_clock = CRM_GetUart0Freq();
            break;
        case 1:
            IO_MUX->REG_PAD_GPIOA_04.bit.PAD_GPIOA_04_FSEL = UART1_TX_IO_MUX_FUNC_SEL;
            SYSTEM_CLK->REG_UART_CLK_CFG.bit.ENA_UART1_CLK = 0x1;
            UART_Reg = (DW_UART_RegDef*)UART1_BASE;
            uart_clock = CRM_GetUart1Freq();
            break;
        case 2:
//            IO_MUX->REG_PAD_GPIOB_06.bit.PAD_GPIOB_06_FSEL = UART2_TX_IO_MUX_FUNC_SEL;
//            IO_MUX->REG_PAD_GPIOA_18.bit.PAD_GPIOA_18_FSEL = UART2_TX_IO_MUX_FUNC_SEL; // UART2 TX @PA18
//            IO_MUX->REG_PAD_GPIOB_00.bit.PAD_GPIOB_00_FSEL = UART2_TX_IO_MUX_FUNC_SEL; // UART2 @PB0
//            AON_IO_MUX->REG_PAD_AON_GPIOB_00.bit.PAD_AON_GPIOB_00_FSEL = 5;
            IO_MUX->REG_PAD_GPIOB_08.bit.PAD_GPIOB_08_FSEL = UART2_TX_IO_MUX_FUNC_SEL; // UART2 @PB8
            SYSTEM_CLK->REG_UART_CLK_CFG.bit.ENA_UART2_CLK = 0x1;
            UART_Reg = (DW_UART_RegDef*)UART2_BASE;
            uart_clock = CRM_GetUart2Freq();
            break;
        }
    }

    uint32_t div = 0;

    // disable all
    UART_Reg->REG_IER.all = 0x0;

    UART_Reg->REG_LCR.bit.dlab = 1;

    div = uart_compute_div(baudrate, uart_clock);

    UART_Reg->REG_DLL.all = (div >> 0) & 0xff;
    UART_Reg->REG_DLH.all = (div >> 8) & 0xff;

    UART_Reg->REG_LCR.bit.dlab = 0;

    // disable parity
    UART_Reg->REG_LCR.bit.pen = 0x0;

    // 8bit
    UART_Reg->REG_LCR.bit.dls = 0x3;

    // one stop bit
    UART_Reg->REG_LCR.bit.stop = 0x0;

    // set tx threshold
    UART_Reg->REG_FCR.all = (0x2 << 4);

    // enable fifo
    UART_Reg->REG_FCR.all |= 0x1;

    /*enable interrupt and register handler*/
    //init_printf(NULL, stdout_putf);
    init_printf(NULL, uart_putf);
}
