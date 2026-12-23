#ifndef LICHII_SESSION_C11_TEST_H
#define LICHII_SESSION_C11_TEST_H

#include "session/lichii.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Built by a C11 compiler without any C++ header, as a frontend in C would do it. */
size_t WriteKeyInputInC(uint8_t* out, size_t capacity, uint16_t usage, uint8_t down);
LxMessageType ReadTypeInC(const uint8_t* message, size_t size);

#ifdef __cplusplus
}
#endif

#endif
