/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CNC_COMMAND_PROTOCOL_H
#define CNC_COMMAND_PROTOCOL_H
#include <stdint.h>
#define CNC_COMMAND_PORT 50010
#define CNC_COMMAND_MAX 255
#define CNC_COMMAND_HEADER 24
#define CNC_COMMAND_REPLY 20
#define CNC_COMMAND_TIMEOUT 50000
/* Initial NUL makes a checked packet an empty command on the old daemon.
 * It cannot be interpreted there as an executable shell header. */
static const unsigned char cnc_command_request_magic[8]={0,'C','N','C','S','C','1',0};
static const unsigned char cnc_command_reply_magic[8]={0,'C','N','C','S','R','1',0};
static inline void cnc_command_put64(unsigned char *bytes,uint64_t value)
{
	for(unsigned int i=0;i<8;i++)bytes[i]=(unsigned char)(value>>(56-i*8));
}
static inline uint64_t cnc_command_get64(const unsigned char *bytes)
{
	uint64_t value=0;
	for(unsigned int i=0;i<8;i++)value=(value<<8)|bytes[i];
	return value;
}
static inline void cnc_command_put_result(unsigned char *bytes,int32_t value)
{
	uint32_t bits=(uint32_t)value;
	for(unsigned int i=0;i<4;i++)bytes[i]=(unsigned char)(bits>>(24-i*8));
}
static inline int32_t cnc_command_get_result(const unsigned char *bytes)
{
	uint32_t bits=0;
	for(unsigned int i=0;i<4;i++)bits=(bits<<8)|bytes[i];
	/* Avoid implementation-defined unsigned-to-signed overflow. */
	return bits<=INT32_MAX?(int32_t)bits:-1-(int32_t)(UINT32_MAX-bits);
}
#endif
