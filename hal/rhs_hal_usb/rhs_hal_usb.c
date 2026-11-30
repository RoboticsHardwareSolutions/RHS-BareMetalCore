#include <rhs.h>
#include <rhs_hal.h>
#include <string.h>
#if !defined(STM32G0B1xx)
#    include "old_rhs_hal_gpio.h"
#endif

#define TAG "RHSHalUsb"

#if defined(STM32G0B1xx)
static const RHSGpioPin usb_dm_pin = {.port = GPIOA, .pin = LL_GPIO_PIN_11};
static const RHSGpioPin usb_dp_pin = {.port = GPIOA, .pin = LL_GPIO_PIN_12};

static void usb_pins_drive_low(void)
{
    rhs_hal_gpio_init(&usb_dm_pin, RHSGpioModeOutputPushPull, RHSGpioPullNo, RHSGpioSpeedHigh);
    rhs_hal_gpio_init(&usb_dp_pin, RHSGpioModeOutputPushPull, RHSGpioPullNo, RHSGpioSpeedHigh);

    rhs_hal_gpio_write(&usb_dm_pin, false);
    rhs_hal_gpio_write(&usb_dp_pin, false);
}

// Floating input - USB peripheral will control these pins
static void usb_pins_release(void)
{
    rhs_hal_gpio_init_simple(&usb_dm_pin, RHSGpioModeInput);
    rhs_hal_gpio_init_simple(&usb_dp_pin, RHSGpioModeInput);
}
#endif

static RHSMutex* s_usb_mutex     = NULL;
static bool      s_usb_available = false;
/* Low-level init */
void rhs_hal_usb_init(void)
{
    if (s_usb_mutex == NULL)
    {
        s_usb_mutex = rhs_mutex_alloc(RHSMutexTypeNormal);
    }
#if defined(STM32F1)
    RCC->APB1RSTR |= RCC_APB1RSTR_USBRST;
    RCC->APB1ENR &= ~RCC_APB1ENR_USBEN;
    gpio_init(PIN('A', 11), RHS_GPIO_MODE_OUTPUT_PP_50MHZ);  // D-
    gpio_init(PIN('A', 12), RHS_GPIO_MODE_OUTPUT_PP_50MHZ);  // D+

    gpio_write(PIN('A', 11), 0);
    gpio_write(PIN('A', 12), 0);

    rhs_delay_ms(40);  // Wait 4ms
    RCC->APB1ENR |= RCC_APB1ENR_USBEN;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_USBRST;

    gpio_init(PIN('A', 11), RHS_GPIO_MODE_INPUT_FLOATING);  // D-
    gpio_init(PIN('A', 12), RHS_GPIO_MODE_INPUT_FLOATING);  // D+

    // Was priority 5 (the most urgent level still safe for FreeRTOS ISR-safe calls, see
    // rhs_hal_interrupt.h's RHSHalInterruptPriority doc comments) -- confirmed on hardware this starved
    // rhs_hal_serial's byte-mode RX interrupt (registered at the Normal/Highest levels, which this
    // peripheral family's priority formula can only push down to 7) under a sustained USB OUT stream: a
    // continuously re-pending priority-5 USB interrupt always wins NVIC's priority arbitration over a
    // pending priority-7+ UART interrupt, so UART RX could starve almost completely (usb_bridge's
    // device->USB path dropped to <1% delivery under concurrent bidirectional load, see
    // test_usb_bridge_serial_stress.py's test_concurrent_bidirectional_large_volume). Lowered to 7, tied
    // with rhs_hal_serial's byte-mode RX (RHSHalInterruptPriorityHighest) -- same-priority pending
    // interrupts don't preempt each other, so NVIC alternates between them instead of one starving the
    // other. BMPLC_XL/G0B1's own main USB interrupt (OTG_FS_IRQn / USB_UCPD1_2_IRQn below) was already at
    // priority 15 (lowest), so neither of those boards ever had this inversion -- this is BMPLC_M-only.
    NVIC_SetPriority(USB_LP_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 7, 0));
    NVIC_SetPriority(USB_HP_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
    NVIC_SetPriority(OTG_FS_WKUP_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));

#elif defined(STM32F4) || defined(STM32F765xx)

#    if defined(BMPLC_XL)
    gpio_init(PIN('G', 10), RHS_GPIO_MODE_INPUT, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_DOWN, 0);
    if (gpio_read(PIN('G', 10)) != 0)
    {
#    endif
        RCC->AHB2ENR |= RCC_AHB2ENR_OTGFSEN;
        gpio_init(PIN('A', 11), RHS_GPIO_MODE_AF, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_NONE, 10);
        gpio_init(PIN('A', 12), RHS_GPIO_MODE_AF, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_NONE, 10);
        NVIC_SetPriority(OTG_FS_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
        NVIC_EnableIRQ(OTG_FS_IRQn);
#    if defined(BMPLC_XL)
    }
    else
    {
        return;  // PG10 low: CAN1 owns PA11/PA12, USB stays off
    }
#    endif

#elif defined(STM32G0B1xx)
    // Enable HSI48 for USB
    RCC->CR |= RCC_CR_HSI48ON;
    while (!(RCC->CR & RCC_CR_HSI48RDY))
        ;  // Wait for HSI48 ready

    // Select HSI48 as USB clock source (CCIPR2.USBSEL = 00b)
    RCC->CCIPR2 &= ~RCC_CCIPR2_USBSEL;

    /* ==========================================================================
     * TODO !!! TEMPORARY: HSI48 + CRS is used only because the board has no crystal.
     * TODO !!! When a crystal oscillator is added, clock USB from it and remove CRS.
     * ======================================================================== */
    // Trim HSI48 by the USB SOF packets: without it the clock is not accurate enough for USB FS
    RCC->APBENR1 |= RCC_APBENR1_CRSEN;
    CRS->CFGR = (CRS->CFGR & ~CRS_CFGR_SYNCSRC) | CRS_CFGR_SYNCSRC_1;
    CRS->CR |= CRS_CR_AUTOTRIMEN | CRS_CR_CEN;

    // Enable VDDUSB (USB voltage detector)
    RCC->APBENR1 |= RCC_APBENR1_PWREN;  // Enable PWR clock if not already
    PWR->CR2 |= PWR_CR2_USV;            // USB supply valid

    // Disable internal pull-up in dead battery pins (UCPD strobe)
    RCC->APBENR2 |= RCC_APBENR2_SYSCFGEN;  // Enable SYSCFG clock
    SYSCFG->CFGR1 |= SYSCFG_CFGR1_UCPD1_STROBE;

    // Reset and disable USB peripheral
    RCC->APBRSTR1 |= RCC_APBRSTR1_USBRST;
    RCC->APBENR1 &= ~RCC_APBENR1_USBEN;

    // Configure USB pins (D-/D+) as output and pull low for USB reset
    usb_pins_drive_low();

    rhs_delay_ms(40);

    // Enable and release USB reset
    RCC->APBENR1 |= RCC_APBENR1_USBEN;
    RCC->APBRSTR1 &= ~RCC_APBRSTR1_USBRST;

    usb_pins_release();

    NVIC_SetPriority(USB_UCPD1_2_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
    NVIC_EnableIRQ(USB_UCPD1_2_IRQn);

#else
#    error "Unknown platform"
#endif
    s_usb_available = true;
    RHS_LOG_I(TAG, "Init OK");
}

void rhs_hal_usb_reinit(void)
{
#if defined(STM32F1)
    RCC->APB1RSTR |= RCC_APB1RSTR_USBRST;
    RCC->APB1ENR &= ~RCC_APB1ENR_USBEN;
    gpio_init(PIN('A', 11), RHS_GPIO_MODE_OUTPUT_PP_50MHZ);  // D-
    gpio_init(PIN('A', 12), RHS_GPIO_MODE_OUTPUT_PP_50MHZ);  // D+

    gpio_write(PIN('A', 11), 0);
    gpio_write(PIN('A', 12), 0);

    rhs_delay_ms(40);  // Wait 40ms
    RCC->APB1ENR |= RCC_APB1ENR_USBEN;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_USBRST;

    gpio_init(PIN('A', 11), RHS_GPIO_MODE_INPUT_FLOATING);  // D-
    gpio_init(PIN('A', 12), RHS_GPIO_MODE_INPUT_FLOATING);  // D+

#elif defined(STM32F4) || defined(STM32F765xx)

#    if defined(BMPLC_XL)
    gpio_init(PIN('G', 10), RHS_GPIO_MODE_INPUT, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_DOWN, 0);
    if (gpio_read(PIN('G', 10)) != 0)
    {
#    endif
        RCC->AHB2ENR |= RCC_AHB2ENR_OTGFSEN;
        gpio_init(PIN('A', 11), RHS_GPIO_MODE_AF, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_NONE, 10);
        gpio_init(PIN('A', 12), RHS_GPIO_MODE_AF, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_NONE, 10);
        NVIC_SetPriority(OTG_FS_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
        NVIC_EnableIRQ(OTG_FS_IRQn);
#    if defined(BMPLC_XL)
    }
    else
    {
        return;  // PG10 low: CAN1 owns PA11/PA12, USB stays off
    }
#    endif

#elif defined(STM32G0B1xx)
    RCC->APBRSTR1 |= RCC_APBRSTR1_USBRST;
    RCC->APBENR1 &= ~RCC_APBENR1_USBEN;
    usb_pins_drive_low();

    rhs_delay_ms(40);
    RCC->APBENR1 |= RCC_APBENR1_USBEN;
    RCC->APBRSTR1 &= ~RCC_APBRSTR1_USBRST;

    usb_pins_release();

    NVIC_SetPriority(USB_UCPD1_2_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
    NVIC_EnableIRQ(USB_UCPD1_2_IRQn);

#else
#    error "Unknown platform"
#endif
    RHS_LOG_I(TAG, "Reinit OK");
}

void rhs_hal_usb_disable(void)
{
#if defined(STM32F1)
    RCC->APB1RSTR |= RCC_APB1RSTR_USBRST;
    RCC->APB1ENR &= ~RCC_APB1ENR_USBEN;
    gpio_init(PIN('A', 11), RHS_GPIO_MODE_OUTPUT_PP_50MHZ);  // D-
    gpio_init(PIN('A', 12), RHS_GPIO_MODE_OUTPUT_PP_50MHZ);  // D+

    gpio_write(PIN('A', 11), 0);
    gpio_write(PIN('A', 12), 0);

#elif defined(STM32F4) || defined(STM32F765xx)

#    if defined(BMPLC_XL)
    gpio_input(PIN('G', 10));  // enables GPIOG clock via AHB1ENR
    if (gpio_read(PIN('G', 10)) != 0)
    {
#    endif
        RCC->AHB2ENR &= ~RCC_AHB2ENR_OTGFSEN;
        gpio_init(PIN('A', 11), RHS_GPIO_MODE_OUTPUT, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_NONE, 0);
        gpio_init(PIN('A', 12), RHS_GPIO_MODE_OUTPUT, RHS_GPIO_OTYPE_PUSH_PULL, RHS_GPIO_SPEED_INSANE, RHS_GPIO_PULL_NONE, 0);
        gpio_write(PIN('A', 11), 0);
        gpio_write(PIN('A', 12), 0);
        NVIC_DisableIRQ(OTG_FS_IRQn);
#    if defined(BMPLC_XL)
    }
    else
    {
        return;  // PG10 low: CAN1 owns PA11/PA12, USB stays off
    }
#    endif

#elif defined(STM32G0B1xx)
    RCC->APBRSTR1 |= RCC_APBRSTR1_USBRST;
    RCC->APBENR1 &= ~RCC_APBENR1_USBEN;
    usb_pins_drive_low();

    NVIC_DisableIRQ(USB_UCPD1_2_IRQn);

#else
#    error "Unknown platform"
#endif
}

extern void descriptor_switch_mode(tusb_desc_device_t* new_desc,
                                   uint8_t const**     new_config,
                                   char const**        new_string_desc_arr,
                                   size_t              new_string_desc_arr_count);

static RHSHalUsbInterface* s_usb_desc = NULL;

static void usb_mount_set(bool configured, bool suspended);

void rhs_hal_usb_set_interface(RHSHalUsbInterface* iface, void* context)
{
    if (iface == s_usb_desc)
        return;

    rhs_mutex_acquire(s_usb_mutex, RHSWaitForever);
    if (s_usb_desc != NULL)
    {
        if (s_usb_desc->deinit)
            s_usb_desc->deinit(s_usb_desc->context);
        // The interface may stop without tusb_deinit(): the host is gone in any case
        usb_mount_set(false, false);
    }
    if (iface != NULL)
    {
        descriptor_switch_mode((tusb_desc_device_t*) iface->device_desc,
                               (uint8_t const**) iface->configuration_arr,
                               (char const**) iface->string_desc_arr,
                               iface->string_desc_arr_count);

        iface->context = context;

        if (iface->init)
            iface->init(iface->context);
    }
    s_usb_desc = iface;
    rhs_mutex_release(s_usb_mutex);
}

bool rhs_hal_usb_is_available(void)
{
    return s_usb_available;
}

RHSHalUsbInterface* rhs_hal_usb_get_interface(void)
{
    return s_usb_desc;
}

/*********************************** MOUNT ************************************/

typedef struct
{
    RHSHalUsbMountCallback callback;
    void*                  context;
} UsbMountSubscriber;

static UsbMountSubscriber s_mount_subscribers[RHS_HAL_USB_MOUNT_CALLBACKS_MAX];
static bool               s_usb_configured = false; /* SET_CONFIGURATION from the host, until umount */
static bool               s_usb_suspended  = false; /* Bus idle: host asleep or cable pulled (no VBUS sensing) */
static volatile bool      s_usb_mounted    = false; /* Last state given to the subscribers */

/* The subscribers are called outside the critical section */
static void usb_mount_update(void)
{
    UsbMountSubscriber subscribers[RHS_HAL_USB_MOUNT_CALLBACKS_MAX];
    bool               changed;
    bool               mounted;

    RHS_CRITICAL_ENTER();
    mounted       = s_usb_configured && !s_usb_suspended;
    changed       = mounted != s_usb_mounted;
    s_usb_mounted = mounted;
    memcpy(subscribers, s_mount_subscribers, sizeof(subscribers));
    RHS_CRITICAL_EXIT();

    if (!changed)
    {
        return;
    }
    RHS_LOG_D(TAG, "%s", mounted ? "Mounted" : "Unmounted");
    for (size_t i = 0; i < RHS_HAL_USB_MOUNT_CALLBACKS_MAX; i++)
    {
        if (subscribers[i].callback != NULL)
        {
            subscribers[i].callback(mounted, subscribers[i].context);
        }
    }
}

static void usb_mount_set(bool configured, bool suspended)
{
    RHS_CRITICAL_ENTER();
    s_usb_configured = configured;
    s_usb_suspended  = suspended;
    RHS_CRITICAL_EXIT();
    usb_mount_update();
}

bool rhs_hal_usb_add_mount_callback(RHSHalUsbMountCallback callback, void* context)
{
    rhs_assert(callback);
    bool added = false;

    RHS_CRITICAL_ENTER();
    for (size_t i = 0; i < RHS_HAL_USB_MOUNT_CALLBACKS_MAX; i++)
    {
        if (s_mount_subscribers[i].callback == NULL)
        {
            s_mount_subscribers[i].callback = callback;
            s_mount_subscribers[i].context  = context;
            added                           = true;
            break;
        }
    }
    RHS_CRITICAL_EXIT();
    return added;
}

void rhs_hal_usb_remove_mount_callback(RHSHalUsbMountCallback callback, void* context)
{
    RHS_CRITICAL_ENTER();
    for (size_t i = 0; i < RHS_HAL_USB_MOUNT_CALLBACKS_MAX; i++)
    {
        if (s_mount_subscribers[i].callback == callback && s_mount_subscribers[i].context == context)
        {
            s_mount_subscribers[i].callback = NULL;
            s_mount_subscribers[i].context  = NULL;
            break;
        }
    }
    RHS_CRITICAL_EXIT();
}

bool rhs_hal_usb_is_mounted(void)
{
    return s_usb_mounted;
}

/* TinyUSB device callbacks, run in the TinyUSB task thread. tusb_deinit() calls tud_umount_cb() when configured. */
void tud_mount_cb(void)
{
    usb_mount_set(true, false);
}

void tud_umount_cb(void)
{
    usb_mount_set(false, false);
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    UNUSED(remote_wakeup_en);
    usb_mount_set(s_usb_configured, true);
}

void tud_resume_cb(void)
{
    usb_mount_set(s_usb_configured, false);
}
