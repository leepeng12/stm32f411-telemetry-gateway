#include "board.h"

#include "FreeRTOS.h"
#include "task.h"
#include "stm32f411xe.h"

#define ADC_VREF_CHANNEL 17U
#define ADC_TEMP_CHANNEL 18U
#define VREFINT_CAL (*(const uint16_t *)0x1FFF7A2AU)
#define TEMP_CAL_30 (*(const uint16_t *)0x1FFF7A2CU)
#define TEMP_CAL_110 (*(const uint16_t *)0x1FFF7A2EU)
#define BUTTON_DEBOUNCE_MS 35U

static volatile uint32_t button_count;
static TickType_t last_button_tick;
static uint32_t reset_flags;

void board_init(void) {
    reset_flags = RCC->CSR;
    RCC->CSR |= RCC_CSR_RMVF;
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOCEN;
    RCC->APB2ENR |= RCC_APB2ENR_SYSCFGEN | RCC_APB2ENR_ADC1EN;
    (void)RCC->AHB1ENR;
    (void)RCC->APB2ENR;

    GPIOA->BSRR = GPIO_BSRR_BR5;
    GPIOA->MODER = (GPIOA->MODER & ~GPIO_MODER_MODER5_Msk) | GPIO_MODER_MODER5_0;

    GPIOC->MODER &= ~GPIO_MODER_MODER13_Msk;
    GPIOC->PUPDR &= ~GPIO_PUPDR_PUPD13_Msk;
    SYSCFG->EXTICR[3] = (SYSCFG->EXTICR[3] & ~SYSCFG_EXTICR4_EXTI13_Msk) |
                       SYSCFG_EXTICR4_EXTI13_PC;
    EXTI->RTSR &= ~EXTI_RTSR_TR13;
    EXTI->FTSR |= EXTI_FTSR_TR13;
    EXTI->PR = EXTI_PR_PR13;
    last_button_tick = xTaskGetTickCount() - pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS);
    NVIC_ClearPendingIRQ(EXTI15_10_IRQn);
    NVIC_SetPriority(EXTI15_10_IRQn, 6U);
    NVIC_EnableIRQ(EXTI15_10_IRQn);
    EXTI->IMR |= EXTI_IMR_MR13;

    // ADC clock 25 MHz, 480 cycle sample time for VREFINT and the shared IN18.
    ADC1_COMMON->CCR = ADC_CCR_ADCPRE_0 | ADC_CCR_TSVREFE;
    ADC1->CR1 = 0U;
    ADC1->CR2 = 0U;
    ADC1->SMPR1 = ADC_SMPR1_SMP17_Msk | ADC_SMPR1_SMP18_Msk;
    ADC1->SQR1 = 0U;
    ADC1->CR2 = ADC_CR2_ADON;
}

void EXTI15_10_IRQHandler(void) {
    if ((EXTI->PR & EXTI_PR_PR13) != 0U) {
        EXTI->PR = EXTI_PR_PR13;
        const TickType_t now = xTaskGetTickCountFromISR();
        if (now - last_button_tick >= pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS)) {
            ++button_count;
            last_button_tick = now;
        }
    }
}

void board_led_set(bool on) {
    GPIOA->BSRR = on ? GPIO_BSRR_BS5 : GPIO_BSRR_BR5;
}

void board_led_toggle(void) {
    board_led_set((GPIOA->ODR & GPIO_ODR_OD5) == 0U);
}

uint32_t board_button_count(void) {
    return button_count;
}

static bool adc_read(uint32_t channel, uint16_t *value) {
    ADC1->SQR3 = channel;
    ADC1->CR2 |= ADC_CR2_SWSTART;
    const TickType_t start = xTaskGetTickCount();
    while ((ADC1->SR & ADC_SR_EOC) == 0U) {
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(2U)) {
            ADC1->CR2 = 0U;
            ADC1->SR = 0U;
            ADC1->CR2 = ADC_CR2_ADON;
            return false;
        }
    }
    *value = (uint16_t)ADC1->DR;
    return true;
}

float board_temperature_c(void) {
    uint16_t vref;
    uint16_t raw_temperature;
    if (!adc_read(ADC_VREF_CHANNEL, &vref) || vref == 0U ||
        !adc_read(ADC_TEMP_CHANNEL, &raw_temperature)) {
        return __builtin_nanf("");
    }

    const float cal_30 = (float)TEMP_CAL_30;
    const float cal_delta = (float)TEMP_CAL_110 - cal_30;
    if (cal_delta == 0.0f || VREFINT_CAL == 0U || VREFINT_CAL == UINT16_MAX) {
        return __builtin_nanf("");
    }
    const float at_cal_vdda = ((float)raw_temperature * (float)VREFINT_CAL) / (float)vref;
    return 30.0f + (at_cal_vdda - cal_30) * (80.0f / cal_delta);
}

uint32_t board_reset_flags(void) {
    return reset_flags;
}

void board_watchdog_start(void) {
    IWDG->KR = 0xCCCCU;
    IWDG->KR = 0x5555U;
    IWDG->PR = 4U;  // Divide LSI by 64, about 3 seconds at 32 kHz.
    IWDG->RLR = 1499U;
    while ((IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0U) {}
    board_watchdog_feed();
}

void board_watchdog_feed(void) {
    IWDG->KR = 0xAAAAU;
}
