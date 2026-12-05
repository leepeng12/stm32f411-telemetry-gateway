#include <stddef.h>
#include <stdint.h>

#include "stm32f411xe.h"

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;
int main(void);

uint32_t SystemCoreClock = 100000000UL;

void Default_Handler(void) {
    __disable_irq();
    for (;;) {
        __NOP();
    }
}

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n-- != 0U) {
        *d++ = *s++;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = dst;
    while (n-- != 0U) {
        *d++ = (uint8_t)c;
    }
    return dst;
}

void SystemInit(void) {
    SCB->VTOR = FLASH_BASE;
    SCB->CPACR |= 0xFUL << 20;
    __DSB();
    __ISB();

    RCC->CR |= RCC_CR_HSION;
    while ((RCC->CR & RCC_CR_HSIRDY) == 0U) {}
    RCC->CFGR &= ~RCC_CFGR_SW_Msk;
    while ((RCC->CFGR & RCC_CFGR_SWS_Msk) != RCC_CFGR_SWS_HSI) {}

    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CR |= PWR_CR_VOS_Msk;  // Scale 1 for 100 MHz.
    FLASH->ACR = FLASH_ACR_ICEN | FLASH_ACR_DCEN | FLASH_ACR_PRFTEN |
                 FLASH_ACR_LATENCY_3WS;
    while ((FLASH->ACR & FLASH_ACR_LATENCY_Msk) != FLASH_ACR_LATENCY_3WS) {}

    RCC->CR &= ~RCC_CR_PLLON;
    while ((RCC->CR & RCC_CR_PLLRDY) != 0U) {}
    // HSI 16 MHz / 16 * 200 / 2 = 100 MHz. PLLQ is unused.
    RCC->PLLCFGR = (16UL << RCC_PLLCFGR_PLLM_Pos) |
                   (200UL << RCC_PLLCFGR_PLLN_Pos) |
                   (5UL << RCC_PLLCFGR_PLLQ_Pos);
    RCC->CFGR = (RCC->CFGR & ~(RCC_CFGR_HPRE_Msk | RCC_CFGR_PPRE1_Msk |
                              RCC_CFGR_PPRE2_Msk)) | RCC_CFGR_PPRE1_DIV2;
    RCC->CR |= RCC_CR_PLLON;
    while ((RCC->CR & RCC_CR_PLLRDY) == 0U) {}
    while ((PWR->CSR & PWR_CSR_VOSRDY) == 0U) {}
    RCC->CFGR = (RCC->CFGR & ~RCC_CFGR_SW_Msk) | RCC_CFGR_SW_PLL;
    while ((RCC->CFGR & RCC_CFGR_SWS_Msk) != RCC_CFGR_SWS_PLL) {}
}

void Reset_Handler(void) {
    SystemInit();

    const uint32_t *src = &_sidata;
    for (uint32_t *dst = &_sdata; dst < &_edata; ++dst) {
        *dst = *src++;
    }
    for (uint32_t *dst = &_sbss; dst < &_ebss; ++dst) {
        *dst = 0U;
    }

    (void)main();
    Default_Handler();
}

void SVC_Handler(void);
void PendSV_Handler(void);
void SysTick_Handler(void);
void DMA1_Stream5_IRQHandler(void);
void DMA1_Stream6_IRQHandler(void);
void USART2_IRQHandler(void);
void EXTI15_10_IRQHandler(void);

__attribute__((section(".isr_vector"), aligned(256)))
const uintptr_t vector_table[16 + EXTI15_10_IRQn + 1] = {
    [0] = (uintptr_t)&_estack,
    [1] = (uintptr_t)Reset_Handler,
    [2] = (uintptr_t)Default_Handler,
    [3] = (uintptr_t)Default_Handler,
    [4] = (uintptr_t)Default_Handler,
    [5] = (uintptr_t)Default_Handler,
    [6] = (uintptr_t)Default_Handler,
    [11] = (uintptr_t)SVC_Handler,
    [12] = (uintptr_t)Default_Handler,
    [14] = (uintptr_t)PendSV_Handler,
    [15] = (uintptr_t)SysTick_Handler,
    [16 + DMA1_Stream5_IRQn] = (uintptr_t)DMA1_Stream5_IRQHandler,
    [16 + DMA1_Stream6_IRQn] = (uintptr_t)DMA1_Stream6_IRQHandler,
    [16 + USART2_IRQn] = (uintptr_t)USART2_IRQHandler,
    [16 + EXTI15_10_IRQn] = (uintptr_t)EXTI15_10_IRQHandler
};
