#ifndef TEMPS_H
#define TEMPS_H

#include <stdbool.h>
#include <stdint.h>

int16_t temps_cold_junction_mv_to_temp_c_x10(uint32_t mv);
int16_t temps_probe_mv_to_temp_c_x10_raw(uint32_t mv, int16_t cj_temp_c_x10);
int16_t temps_left_probe_mv_to_temp_c_x10(uint32_t mv, int16_t cj_temp_c_x10);
int16_t temps_right_probe_mv_to_temp_c_x10(uint32_t mv, int16_t cj_temp_c_x10);
int16_t temps_c_to_f_x10(int16_t cx10);

/* The unified offset, setting unified_offset_c_x10: how far the board is from the probes' temperature.
 *     board(T) = T + offset * (T - 25) / 175    for a sensor temperature T above 25 C, and T at or below.
 * The controller, stops and tuning work in sensor temperatures. What the user sets (profiles, BAKE) and what is shown,
 * logged or sent are board temperatures. All of it is C x10 and is the identity at offset 0. */
#define TEMPS_SETPOINT_MAX_C_X10 2600 /* No sensor setpoint is above this. */
int16_t temps_board_c_x10(int16_t sensor_c_x10);
/* The sensor temperature at which the board reads this, not held to the limit. temps_board_c_x10 of it is within 0.1 C
 * of board_c_x10, and exactly it for an offset of 0 or less. */
int16_t temps_sensor_c_x10(int16_t board_c_x10);
/* The same held to the limit: the setpoint for a board temperature the user asked for. */
int16_t temps_setpoint_c_x10(int16_t board_c_x10);
bool temps_setpoint_limited(int16_t board_c_x10);
/* The highest board temperature a setpoint can reach, rounded down so that it is never overstated. */
int16_t temps_board_max_c_x10(void);
/* A sensor setpoint as shown: one at the limit reads as temps_board_max_c_x10. */
int16_t temps_board_setpoint_c_x10(int16_t sensor_c_x10);
/* A side as shown beside the average: it moves by what the average moves, so the gap shown is the gap measured. */
int16_t temps_shown_side_c_x10(int16_t side_c_x10, int16_t average_c_x10);

#endif /* TEMPS_H */
