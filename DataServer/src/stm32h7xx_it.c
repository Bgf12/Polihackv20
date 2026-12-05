/**
 * @file    stm32h7xx_it.c
 * @brief   Cortex-M7 exception handlers. SysTick is the HAL time base.
 *          Ethernet and UART are polled from the main loop; the ETH IRQ
 *          (ETH_IRQHandler in ethernetif.c) only wakes the core from __WFI().
 */
#include "stm32h7xx_hal.h"
#include "debug_log.h"

void SysTick_Handler(void)
{
    HAL_IncTick();
}

void NMI_Handler(void)
{
    for (;;) {
    }
}

static void fault_report(const char *name)
{
    log_printf("\r\n!!! %s  CFSR=0x%08lx HFSR=0x%08lx MMFAR=0x%08lx BFAR=0x%08lx\r\n", name,
               (unsigned long)SCB->CFSR, (unsigned long)SCB->HFSR,
               (unsigned long)SCB->MMFAR, (unsigned long)SCB->BFAR);
    debug_log_flush_blocking(50);  /* SysTick may be dead: bounded by ring size anyway */
    NVIC_SystemReset();            /* a gateway must come back on its own */
}

void HardFault_Handler(void)  { fault_report("HardFault"); }
void MemManage_Handler(void)  { fault_report("MemManage"); }
void BusFault_Handler(void)   { fault_report("BusFault"); }
void UsageFault_Handler(void) { fault_report("UsageFault"); }
void SVC_Handler(void)        {}
void DebugMon_Handler(void)   {}
void PendSV_Handler(void)     {}
