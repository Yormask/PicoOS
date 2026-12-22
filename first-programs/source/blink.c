#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

static void flash(int on_ms, int off_ms) {
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);
    sleep_ms(on_ms);
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 0);
    sleep_ms(off_ms);
}

// Heartbeat: two short flashes, then a pause.
int main(void) {
    if (cyw43_arch_init()) return -1;   // the LED is wired to the Wi-Fi chip
    while (true) {
        flash(100, 100);
        flash(100, 700);
    }
}
