#ifndef MYKERNEL_SERIAL_H
#define MYKERNEL_SERIAL_H

#include "ktypes.h"

uint8_t mykernel_serial_getc(void);
bool mykernel_serial_has_data(void);

#endif /* MYKERNEL_SERIAL_H */
