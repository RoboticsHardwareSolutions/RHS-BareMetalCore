#include "rhs.h"
#include "rhs_hal.h"
#include "rhs_hal_gpio.h"

// Ethernet MAC GPIO pins, RMII
#if defined(STM32F407xx) || defined(STM32F765xx)
static const RHSGpioPin eth_pins[] = {
    {.port = GPIOA, .pin = LL_GPIO_PIN_1},   // ETH_RMII_REF_CLK
    {.port = GPIOA, .pin = LL_GPIO_PIN_2},   // ETH_RMII_MDIO
    {.port = GPIOA, .pin = LL_GPIO_PIN_7},   // ETH_RMII_CRS_DV
    {.port = GPIOB, .pin = LL_GPIO_PIN_11},  // ETH_RMII_TX_EN
    {.port = GPIOB, .pin = LL_GPIO_PIN_12},  // ETH_RMII_TXD0
    {.port = GPIOB, .pin = LL_GPIO_PIN_13},  // ETH_RMII_TXD1
    {.port = GPIOC, .pin = LL_GPIO_PIN_1},   // ETH_RMII_MDC
    {.port = GPIOC, .pin = LL_GPIO_PIN_4},   // ETH_RMII_RXD0
    {.port = GPIOC, .pin = LL_GPIO_PIN_5},   // ETH_RMII_RXD1
};
#else
#    error "Please define Ethernet pins for your STM32 model"
#endif

#define ETH_PINS_COUNT (sizeof(eth_pins) / sizeof(eth_pins[0]))

void rhs_hal_eth_init(void)
{
    // Initialise Ethernet. Enable MAC GPIO pins for STM32F407
    for (size_t i = 0; i < ETH_PINS_COUNT; i++)
    {
        rhs_hal_gpio_init_ex(&eth_pins[i],
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedVeryHigh,
                             RHSGpioAltFnETH);
    }
    NVIC_EnableIRQ(ETH_IRQn);  // Setup Ethernet IRQ handler
    RCC->APB2ENR |= RCC_APB2ENR_SYSCFGEN;
    SYSCFG->PMC |= SYSCFG_PMC_MII_RMII_SEL;  // Use RMII. Goes first!

    // Enable Ethernet MAC clocks
    RCC->AHB1ENR |= RCC_AHB1ENR_ETHMACEN | RCC_AHB1ENR_ETHMACTXEN | RCC_AHB1ENR_ETHMACRXEN;

    // Perform hardware reset of Ethernet MAC peripheral
    RCC->AHB1RSTR |= RCC_AHB1RSTR_ETHMACRST;

    // Wait until reset is applied
    while ((RCC->AHB1RSTR & RCC_AHB1RSTR_ETHMACRST) == 0)
        ;

    // Release reset
    RCC->AHB1RSTR &= ~RCC_AHB1RSTR_ETHMACRST;

    // Wait until reset is released and MAC registers return to default values
    while ((RCC->AHB1RSTR & RCC_AHB1RSTR_ETHMACRST) != 0 || (ETH->MACCR & 0x00008000) == 0)
        ;
}

void rhs_hal_eth_deinit(void)
{
    // Disable Ethernet IRQ handler
    NVIC_DisableIRQ(ETH_IRQn);

    // Disable Ethernet MAC clocks
    RCC->AHB1ENR &= ~(RCC_AHB1ENR_ETHMACEN | RCC_AHB1ENR_ETHMACTXEN | RCC_AHB1ENR_ETHMACRXEN);
    SYSCFG->PMC &= ~SYSCFG_PMC_MII_RMII_SEL;  // Use RMII. Goes first!

    // Reset GPIO pins to default state
    for (size_t i = 0; i < ETH_PINS_COUNT; i++)
    {
        rhs_hal_gpio_init(&eth_pins[i], RHSGpioModeInput, RHSGpioPullNo, RHSGpioSpeedLow);
    }
}
