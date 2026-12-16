#pragma once
#ifdef TRACKER_TCALL
#define MODEM_TX 26
#define MODEM_RX 25
#define MODEM_DTR 14
#define MODEM_BAUD 115200
#else
#define MODEM_TX 27
#define MODEM_RX 26
#define MODEM_DTR 25
#define MODEM_BAUD 9600
#endif
