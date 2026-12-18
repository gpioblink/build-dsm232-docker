//---------------------------------------------------------------------------
// Module Name: EDID.c
// Module Description: ParseEDID
//
// Copyright ?2005-2008, SII, Inc.  All rights reserved.
//---------------------------------------------------------------------------
#include <linux/types.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/device.h>
#include <linux/slab.h>

#include "TypeDefs.h"
#include "EDID.h"
#include "cnc-hdmi-edid.h"
#include "SiIIIC.h"
#include "SiITX.h"
#include "SiITXHDCP.h"
#include "si_apiCEC.h"
#include "hdmi_api.h"

extern BYTE EDID_ERROR;
BYTE *EDID_Raw_Data;
int EDID_Raw_Data_Length;
Type_EDID_Descriptors EDID_Data;

BYTE BlockReadEDID( BYTE NBytes, BYTE Addr, BYTE * Data )
{
	if (!NBytes) return 0;
	if (!Data) { EDID_ERROR = IS_EDID_ERROR; return 1; }
	TmpD.MDDC.SlaveAddr = EDID_SLV;
	TmpD.MDDC.Offset = MDDCReadOffset();
	TmpD.MDDC.RegAddr = Addr;
	TmpD.MDDC.NBytesLSB = NBytes;
	TmpD.MDDC.NBytesMSB = 0;
	TmpD.MDDC.Dummy = 0;
	if(TmpD.MDDC.Offset)
		TmpD.MDDC.Cmd = MASTER_CMD_ENH_RD;
	else
		TmpD.MDDC.Cmd = MASTER_CMD_SEQ_RD;
	//TmpD.MDDC.PData = Data;
	BlockRead_MDDC(&TmpD.MDDC, Data);
	return EDID_ERROR ? 1 : 0;
}

static void UpdateCRC16WithByte( WORD * pCRC, BYTE Data )
{
	BYTE i;
	WORD XORedIn, CRC;

	CRC = *pCRC;
	for(i = 0; i < 8; i++)
	{
		XORedIn = (WORD)Data ^ CRC; Data >>=1;
		CRC >>=1;
		if(XORedIn & MASK_LSBit)
			CRC ^=POLYNOM;
	}
	*pCRC = CRC;
}

void UpdateCRC16WithBlock( WORD * pCRC, BYTE NBytes, BYTE * Data )
{
	BYTE i;

	for (i = 0; i < NBytes; i++)
	{
		UpdateCRC16WithByte( pCRC, Data[i] );
	}
}

BYTE Parse861CEC(BYTE *Data)
{
	struct cnc_hdmi_cec_address address;

	if (cnc_hdmi_parse_cec(Data, &address))
		return 255;
	EDID_Data.HDMI_Sink = address.hdmi;
	if (address.hdmi) {
		EDID_Data.CEC_A_B = address.physical >> 8;
		EDID_Data.CEC_C_D = address.physical;
		if (address.physical != SI_CecGetDevicePA())
			SI_CecSetDevicePA(address.physical);
	}
	return 0;
}


static int cnc_edid_read_block(void *context, unsigned int block, BYTE *data)
{
	if (hlWriteByte_8BA(TX_SLV0, MDDC_SEGMENT_ADDR, block / 2))
		return 1;
	return BlockReadEDID(128, (block & 1) * 128, data);
}

static void *cnc_edid_allocate(void *context, unsigned int length)
{
	return kmalloc(length, GFP_KERNEL);
}

static void cnc_edid_release(void *context, void *data)
{
	kfree(data);
}

static int cnc_edid_reset_segment(void *context)
{
	return hlWriteByte_8BA(TX_SLV0, MDDC_SEGMENT_ADDR, 0);
}

void EDIDProcessing(void)
{
	const struct cnc_hdmi_edid_io io = {
		.read_block = cnc_edid_read_block,
		.allocate = cnc_edid_allocate,
		.release = cnc_edid_release,
		.reset_segment = cnc_edid_reset_segment,
	};
	struct cnc_hdmi_edid result;
	BYTE *previous = EDID_Raw_Data;
	unsigned short physical = 0xffff;
	int error = cnc_hdmi_edid_acquire(&io, siiTX.siiTXInputVideoType, &result);

	if (!error) {
		EDID_Raw_Data = result.data;
		EDID_Raw_Data_Length = result.length;
		siiTX.siiTXOutputVideoType = result.video_type;
		siiTX.siiTXOutputState = result.hdmi ? CABLE_PLUGIN_HDMI_OUT : CABLE_PLUGIN_DVI_OUT;
		EDID_Data.HDMI_Sink = result.hdmi;
		physical = result.physical;
	} else {
		EDID_Raw_Data_Length = 0;
		EDID_Raw_Data = NULL;
		siiTX.siiTXOutputVideoType = 0;
		siiTX.siiTXOutputState = error == -2 ? CABLE_PLUGIN_DVI_OUT :
			error == -3 ? CABLE_PLUGIN_CHECK_EDID : CABLE_UNPLUG_;
		EDID_Data.HDMI_Sink = 0;
	}
	/* SiI9034's retained policy is 24-bit output. Never carry stale sink
	 * color/CEC capabilities into DVI, failed acquisition or another sink.
	 */
	siiTX.siiTXOutputColorDepth = 0;
	EDID_ERROR = error ? IS_EDID_ERROR : NO_EDID_ERROR;
	EDID_Data.CEC_A_B = physical >> 8;
	EDID_Data.CEC_C_D = physical;
	if (SI_CecGetDevicePA() != physical)
		SI_CecSetDevicePA(physical);
	kfree(previous);
}

const BYTE * CSTVOUT_GetHDMIEdidRawData(unsigned int *edid_data_len)
{
	if (EDID_Raw_Data_Length == 0)
	{
		*edid_data_len = 0;
		return NULL;
	}

	*edid_data_len = EDID_Raw_Data_Length;
	return EDID_Raw_Data;
}
