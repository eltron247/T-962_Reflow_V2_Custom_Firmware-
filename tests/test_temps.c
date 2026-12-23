#include "settings.h"
#include "temps.h"
#include "test.h"

static void table_values(void)
{
    static const struct { unsigned mv; int temp; } probes[] = {
        {0, 250}, {416, 1000}, {960, 2000}, {1396, 2800}
    }, ntc[] = {
        {1605, 250}, {199, 1000}, {461, 700}, {94 * 3300 / (5100 + 94), 1500}
    };
    settings_init();
    CHECK(temps_c_to_f_x10(0) == 320 && temps_c_to_f_x10(300) == 860 && temps_c_to_f_x10(2600) == 5000);
    for (unsigned i = 0; i < sizeof ntc / sizeof *ntc; ++i)
        CHECK(abs(temps_cold_junction_mv_to_temp_c_x10(ntc[i].mv) - ntc[i].temp) <= 20);
    for (unsigned i = 0; i < sizeof probes / sizeof *probes; ++i) {
        CHECK(abs(temps_left_probe_mv_to_temp_c_x10(probes[i].mv, 250) - probes[i].temp) <= 20);
        CHECK(abs(temps_right_probe_mv_to_temp_c_x10(probes[i].mv, 250) - probes[i].temp) <= 20);
    }
}

int main(void) { return test_case("temperature tables", table_values); }
