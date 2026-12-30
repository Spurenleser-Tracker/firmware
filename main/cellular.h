#pragma once
#include <stdbool.h>
#include "tracker.h"
bool cellular_connect(const tracker_config_t *config,bool prefer_lte);
void cellular_disconnect(void);
#ifdef TRACKER_TCALL
bool modem_session_allowed(bool roaming);
#endif
bool modem_data_begin(const tracker_config_t *config,bool prefer_lte);
void modem_data_end(void);

#ifdef TRACKER_CMUX
unsigned cellular_session_uses(void);
bool cellular_keep_live(const tracker_config_t *config);
void cellular_check_live(const tracker_config_t *config);
#endif
