#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

// Turns the onboard LED on and keeps it on.
int main(void) {
    if (cyw43_arch_init()) return -1;   // the LED is wired to the Wi-Fi chip
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);
    while (true) sleep_ms(1000);
}
