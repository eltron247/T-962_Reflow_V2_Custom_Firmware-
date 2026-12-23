#include "commands.h"
#include "serial_log.h"
#include <string.h>

#define LINE_LIMIT 250U

static const char *const help[] = {
    "# help ?\n",
    "# about\n",
    "# values\n",
    "# list profiles\n",
    "# list settings\n",
    "# select profile <id>\n",
    "# reflow\n",
    "# bake <C> [seconds]\n",
    "# stop\n",
    "# quiet\n",
    "# setting <id> <value>\n",
    "# dump profile <id>\n",
    "# export profile <id>\n",
    "# import profile <slot> t,t,...\n",
    "# import steps <slot> t/s,t/s,...\n",
    "# name profile <slot> <text>\n",
    "# backup\n",
    "# eeprom dump\n",
    NULL,
};

static char line[LINE_LIMIT + 1U];
static unsigned length;
static enum { LINE_OK, LINE_LONG, LINE_DAMAGED } line_state;
static bool seen_end, prior_end;
static const char *const *reply_data;
static const char *reply_end;

void commands_init(void)
{
    length = 0;
    line_state = LINE_OK;
    seen_end = prior_end = false;
    reply_data = NULL;
    reply_end = NULL;
}

bool commands_heat_start_allowed(void)
{
    return prior_end;
}

static void dispatch(void)
{
    if (line_state == LINE_DAMAGED) {
        reply_end = "# error: damaged line\n";
    } else if (line_state == LINE_LONG) {
        reply_end = "# error: line too long\n";
    } else {
        line[length] = '\0';
        if (!strcmp(line, "help") || !strcmp(line, "?")) {
            reply_data = help;
            reply_end = "# ok\n";
        } else {
            reply_end = "# error: unknown command\n";
        }
    }
}

void commands_task(void)
{
    if (reply_end) {
        if (reply_data && *reply_data) {
            if (serial_log_reply_line(*reply_data))
                ++reply_data;
        } else if (serial_log_reply_line(reply_end)) {
            reply_data = NULL;
            reply_end = NULL;
        }
        return;
    }

    for (unsigned pending = serial_rx_pending(); pending; --pending) {
        uint8_t byte = serial_rx_read();
        if (byte == '\r' || byte == '\n') {
            prior_end = seen_end;
            seen_end = true;
            if (!length && line_state == LINE_OK)
                continue;
            dispatch();
            length = 0;
            line_state = LINE_OK;
            return;
        }
        if (byte < 0x20U || byte > 0x7EU)
            line_state = LINE_DAMAGED;
        else if (line_state == LINE_OK) {
            if (length == LINE_LIMIT)
                line_state = LINE_LONG;
            else
                line[length++] = (char)byte;
        }
    }
}
