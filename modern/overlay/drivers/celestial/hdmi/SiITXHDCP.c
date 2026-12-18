//------------------------------------------------------------------------------
// Module Name: SiITXHDCP.c
// Module Description: SiITX HDCP
//
// Copyright ?2005-2008, SII, Inc.  All rights reserved.
//------------------------------------------------------------------------------
#include <linux/kernel.h>
#include <linux/delay.h>
#include <linux/string.h>
#include <linux/jiffies.h>

#include "TypeDefs.h"
#include "SiIIIC.h"
#include "SiITX.h"
#include "SiITXDefs.h"
#include "SiITXHDCP.h"
#include "cnc-hdmi-ddc.h"
#include "cnc-hdmi-auth.h"
#include "SiITXInfoPkts.h"

TmpDType TmpD;

extern BYTE EDID_ERROR;
BYTE DownStreamAuthState = NO_HDCP;
BYTE MX_TX[8];
/* The legacy downstream-information ABI can represent 31 KSVs. Hash the
 * complete protocol stream, but never overrun that fixed-size cache. */
BYTE KSV_BUF[CNC_HDCP_KSV_CACHE_BYTES];
BYTE BKSV_DATA[HDCP1X_KSV_SIZE];

#ifdef REPEATER_SUPPORT
#include <stdlib.h>
#include <string.h>

#define HDCP1X_RETRY_TIMEOUT      2000
int hdcp1xInitiatedFromSource = 0;
#endif

//------------------------------------------------------------------------------
void siiTXSetEncryption( BYTE OnOff ){
	BYTE RegVal;

	RegVal = hlReadByte_8BA( TX_SLV0, HDCP_CTRL_ADDR );
	if( OnOff )
		hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal | BIT_ENC_EN);
	else
		hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal & ~BIT_ENC_EN);
}

//------------------------------------------------------------------------------

//------------------------------------------------------------------------------
static int cnc_ddc_sleep_us(unsigned int usecs)
{
	udelay(usecs);
	return 0;
}

void BlockRead_MDDC(MDDCType *command, BYTE *data)
{
	const struct cnc_hdmi_ddc_io io = {
		.read_byte = hlReadByte_8BA,
		.write_byte = hlWriteByte_8BA,
		.read_block = siiReadBlockHDMI,
		.write_block = siiWriteBlockHDMI,
		.sleep_us = cnc_ddc_sleep_us,
		.poll_delay_us = 2000,
		.send_cp = siiTXSendCP_Packet,
		.encryption = siiTXSetEncryption,
	};

	EDID_ERROR = cnc_hdmi_ddc_read(&io, (BYTE *)command, data) ?
		IS_EDID_ERROR : NO_EDID_ERROR;
}

//------------------------------------------------------------------------------
void BlockWrite_MDDC(MDDCType *command)
{
	const struct cnc_hdmi_ddc_io io = {
		.read_byte = hlReadByte_8BA, .write_byte = hlWriteByte_8BA,
		.read_block = siiReadBlockHDMI, .write_block = siiWriteBlockHDMI,
		.sleep_us = cnc_ddc_sleep_us, .poll_delay_us = 2000,
		.send_cp = siiTXSendCP_Packet, .encryption = siiTXSetEncryption,
	};

	EDID_ERROR = cnc_hdmi_ddc_write(&io, (BYTE *)command,
				       command ? command->PData : NULL) ?
		IS_EDID_ERROR : NO_EDID_ERROR;
}

//------------------------------------------------------------------------------
void MDDCBlockReadHDCPRX( BYTE NBytes, BYTE Addr, BYTE * pData ){

	TmpD.MDDC.SlaveAddr = HDCPRX_SLV;
	TmpD.MDDC.Offset = 0;
	TmpD.MDDC.RegAddr = Addr;
	TmpD.MDDC.NBytesLSB = NBytes;
	TmpD.MDDC.NBytesMSB = 0;
	TmpD.MDDC.Dummy = 0;
	TmpD.MDDC.Cmd = MASTER_CMD_SEQ_RD;
	//TmpD.MDDC.PData = pData; //Oscar remove on 05/23/2008
	BlockRead_MDDC(&TmpD.MDDC, pData);
}

//------------------------------------------------------------------------------
void MDDCBlockWriteHDCPRX( BYTE NBytes, BYTE Addr, BYTE * pData ){

	TmpD.MDDC.SlaveAddr = HDCPRX_SLV;
	TmpD.MDDC.Offset = 0;
	TmpD.MDDC.RegAddr = Addr;
	TmpD.MDDC.NBytesLSB = NBytes;
	TmpD.MDDC.NBytesMSB = 0;
	TmpD.MDDC.Dummy = 0;
	//TmpD.MDDC.Cmd = MASTER_CMD_SEQ_WR;
	TmpD.MDDC.Cmd = MASTER_CMD_CLEAR_FIFO; //Oscar add on 05/23/2008
	TmpD.MDDC.PData = pData;
	BlockWrite_MDDC(&TmpD.MDDC);
}

//------------------------------------------------------------------------------
void MDDCInitReadBlockFromFIFO( BYTE Addr, WORD NBytes )
{
	const struct cnc_hdmi_ddc_io io = {
		.write_byte = hlWriteByte_8BA, .write_block = siiWriteBlockHDMI,
	};
	EDID_ERROR = cnc_hdmi_ddc_fifo_begin(&io, (BYTE *)&TmpD.MDDC, Addr, NBytes) ?
		IS_EDID_ERROR : NO_EDID_ERROR;
}

//------------------------------------------------------------------------------
void MDDCTakeBlockFromFIFO( BYTE NBytes, BYTE * Data ){
	const struct cnc_hdmi_ddc_io io = {
		.read_byte = hlReadByte_8BA, .write_byte = hlWriteByte_8BA,
		.read_block = siiReadBlockHDMI, .sleep_us = cnc_ddc_sleep_us,
		.send_cp = siiTXSendCP_Packet, .encryption = siiTXSetEncryption,
	};
	if (!EDID_ERROR)
		EDID_ERROR = cnc_hdmi_ddc_fifo_take(&io, NBytes, Data) ?
			IS_EDID_ERROR : NO_EDID_ERROR;
}

static void CompleteFIFORead(void)
{
	const struct cnc_hdmi_ddc_io io = {
		.read_byte = hlReadByte_8BA, .write_byte = hlWriteByte_8BA,
		.sleep_us = cnc_ddc_sleep_us,
		.send_cp = siiTXSendCP_Packet, .encryption = siiTXSetEncryption,
	};
	if (!EDID_ERROR)
		EDID_ERROR = cnc_hdmi_ddc_fifo_finish(&io) ? IS_EDID_ERROR : NO_EDID_ERROR;
}

//------------------------------------------------------------------------------
BYTE CheckValidityHDCPDevice( BYTE * Data )
{
	BYTE i, j, Ones = 0, Mask = 0x01;
	BYTE Result;

	for( i = 0; i < 5; i++ ){
		Mask = 0x01;
		for( j = 0; j < 8; j++ ){
			if( Data[i] & Mask )
				Ones++;
			Mask <<= 1;
		}
	}
	if(Ones == 20)
		Result = TRUE;
	else
		Result = FALSE;

	return Result;
}

//------------------------------------------------------------------------------
void ReleaseCPReset( void ){
	BYTE RegVal;

	RegVal = hlReadByte_8BA( TX_SLV0, HDCP_CTRL_ADDR );
	hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal | BIT_CP_RESET_N );
}

//------------------------------------------------------------------------------
static BYTE IsRepeater( void ){
	BYTE RegVal = 0;

	MDDCBlockReadHDCPRX(1, DDC_BCAPS_ADDR , &RegVal);
	return RegVal & DDC_BIT_REPEATER;
}

//------------------------------------------------------------------------------
static void RepeaterBitInTX( BYTE RXMode ){
	BYTE RegVal;

	RegVal = hlReadByte_8BA( TX_SLV0, HDCP_CTRL_ADDR );
	if (RXMode)
		hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal | BIT_RX_REPEATER );
	else
		hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal & (~BIT_RX_REPEATER) );
}

//------------------------------------------------------------------------------
static void GenerateAN( void ){
	BYTE RegVal;

	RegVal = hlReadByte_8BA( TX_SLV0, HDCP_CTRL_ADDR);
	hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal & (~ BIT_AN_STOP)); // Start AN Gen
	//halDelayMS(10);
	mdelay(1000); //duliguo delete for speed up simulation
	hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal | BIT_AN_STOP); // Stop AN Gen
	//hlWriteByte_8BA( TX_SLV0, HDCP_CTRL_ADDR, RegVal | BIT_AN_STOP); // Stop AN Gen(need to write 2 times refer to PR doc)
}

//------------------------------------------------------------------------------
static BYTE IsBKSVError( void ){
	return hlReadByte_8BA( TX_SLV0, HDCP_CTRL_ADDR) & BIT_BKSV_ERROR;
}

//------------------------------------------------------------------------------
void AreR0sMatch( BYTE * Match ){
	WORD R0RX = 0, R0TX = 0;
	*Match = FALSE;

	MDDCBlockReadHDCPRX( 2, DDC_Ri_ADDR, (BYTE *)&R0RX );
	if (EDID_ERROR) {
		siiTXSendCP_Packet(ON);
		siiTXSetEncryption(OFF);
		RiCheckInterruptMask(OFF);
		return;
	}
	siiReadBlockHDMI( TX_SLV0, Ri_ADDR, 2, (BYTE *)&R0TX );
	if(R0RX == R0TX)
		*Match = TRUE;
	else
		*Match = FALSE;
	DEBUG_PRINTK("----------------HDCP R0RX is 0x%04x,R0TX is 0x%04x-------------\n",R0RX,R0TX);

}

//------------------------------------------------------------------------------
static void MakeCopyM0( void ){
	int i=0;
	hlWriteByte_8BA( TX_SLV0, SHA_CONTROL_ADDR, ( hlReadByte_8BA( TX_SLV0, SHA_CONTROL_ADDR ) | BIT_M0_READ_EN ) );
	siiReadBlockHDMI( TX_SLV0, AN_ADDR, 8, MX_TX );
#if 1
	for(i=0;i<=7;++i)
	{
		DEBUG_PRINTK("HDCP TX M[%d]=%x\n",i,MX_TX[i]);
	}
#endif
	hlWriteByte_8BA( TX_SLV0, SHA_CONTROL_ADDR, ( hlReadByte_8BA( TX_SLV0, SHA_CONTROL_ADDR ) | ~BIT_M0_READ_EN ) ); //Oscar
}

static  BYTE IsRiReady(void)
{
	return hlReadByte_8BA(TX_SLV0,HDCP_CTRL_ADDR)& BIT_RiREADY;
}
//------------------------------------------------------------------------------
void RiCheckInterruptMask( BYTE Enabled ){
	BYTE RegVal;

	RegVal = hlReadByte_8BA( TX_SLV0, HDMI_INT1_MASK );
	if( Enabled )
		hlWriteByte_8BA( TX_SLV0, HDMI_INT1_MASK, RegVal | BIT_INT_Ri_CHECK );
	else
		hlWriteByte_8BA( TX_SLV0, HDMI_INT1_MASK, RegVal &(~ BIT_INT_Ri_CHECK) );
}

//#define SII_DUMP_UART
void printAuthState( void )
{
#ifdef SII_DUMP_UART
	printk("{DownStreamAuthState}: ");
	switch( DownStreamAuthState )
	{
		case NO_HDCP:
			printk("No HDCP");
			break;
		case NO_DEVICE_WITH_HDCP_SLAVE_ADDR:
			printk("No HDCP Dev with HDCP Slave Addr");
			break;
		case NO_ACK_FROM_HDCP_DEV:
			printk("No ACK from HDCP dev");
			break;
		case BKSV_ERROR:
			printk("BKSV Err");
			break;
		case R0s_ARE_MISSMATCH:
			printk("R0 Err");
			break;
		case RIs_ARE_MISSMATCH:
			printk("Ri Err");
			break;
		case AUTHENTICATED:
			printk("Authenticated");
			break;
		case REPEATER_AUTH_REQ:
			printk("Rptr Auth. Req");
			break;
		case REQ_SHA_CALC:
			printk("Req SHA calc");
			break;
		case REQ_SHA_HW_CALC:
			printk("Req SHA HW calc");
			break;
		case FAILED_ViERROR:
			printk("V Err");
			break;
		case REAUTHENTATION_REQ:
			printk("Reauthentication Req");
			break;
		case REQ_AUTHENTICATION:
			printk("Req authentication");
			break;
		default:
			printk("Unknown %02i", DownStreamAuthState);
			break;
	}
	printk("\n");
#else
	if (DownStreamAuthState == AUTHENTICATED)
		printk("HDCP Authenticated\n");
	return;
#endif
}

BYTE siiTXHDCP_CheckHPDChanged( void )
{
	BYTE INT_HPD;

	INT_HPD = hlReadByte_8BA( TX_SLV0, HDMI_INT1_ADDR );
	if ((INT_HPD >> 6) & 1) // HPD Changed
	{
		if (!(hlReadByte_8BA( TX_SLV0, TX_STAT_ADDR ) & BIT_HPD_PIN))   // HPD deasserted
		{
			// clear irq
			//INT_HPD &= 1<<6;
			//hlWriteByte_8BA(TX_SLV0, HDMI_INT1_ADDR, INT_HPD);
			return NO_DEVICE_WITH_HDCP_SLAVE_ADDR;
		}
		else    // HPD asserted
		{
			// clear irq
			//INT_HPD &= 1<<6;
			//hlWriteByte_8BA(TX_SLV0, HDMI_INT1_ADDR, INT_HPD);
			return REAUTHENTATION_REQ;
		}
	}

	return HPD_NOT_CHANGED;
}

//static struct timeval tm_start_part2;
//static struct timeval tm_now_part2;
unsigned long tm_start_part2, tm_now_part2;
//------------------------------------------------------------------------------
static BYTE siiTXHDCP_Authentication( void )
{
	int i = 0;
	int n = 0;
	BYTE AN_KSV_Data[8];
	BYTE R0sMatch;
	BYTE HPDStatus;

	DEBUG_PRINTK("HDCP Authentication Begin...\n");
	// Check BKSV validity (20 bits "1" and 20 bits "0")

	n = 20;
	while(n--)
	{
		HPDStatus = siiTXHDCP_CheckHPDChanged();
		if (HPDStatus != HPD_NOT_CHANGED)
		{
			printk("----------------Return : HPD Changed -------------------------\n");
			return HPDStatus;
		}
		udelay(1000);
	}

	MDDCBlockReadHDCPRX( 5, DDC_BKSV_ADDR , AN_KSV_Data ); // Read BKSV from RX
	if (EDID_ERROR) return NO_ACK_FROM_HDCP_DEV;
	if( !CheckValidityHDCPDevice(AN_KSV_Data) )    // Check BKSV validity
		return NO_DEVICE_WITH_HDCP_SLAVE_ADDR;  // No 20 ones and zeros

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	DEBUG_PRINTK("----------------HDCP Release CP and Generate AN----------------\n");
	ReleaseCPReset();

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	// Set TX repeater bit if downstream device is a repeater
	i = IsRepeater();
	if (EDID_ERROR) return NO_ACK_FROM_HDCP_DEV;
	if (i)
	{
		RepeaterBitInTX( ON );
	}
	else
	{
		RepeaterBitInTX( OFF );
	}

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	// Generate 8 bytes random data and write them to RX
	GenerateAN();
	siiReadBlockHDMI( TX_SLV0, AN_ADDR, 8, AN_KSV_Data );     // Read AN

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	//test only
#if 0
	AN_KSV_Data[0] =0x03;
	AN_KSV_Data[1] =0x04;
	AN_KSV_Data[2] =0x07;
	AN_KSV_Data[3] =0x0c;
	AN_KSV_Data[4] =0x13;
	AN_KSV_Data[5] =0x1c;
	AN_KSV_Data[6] =0x27;
	AN_KSV_Data[7] =0x34;

	siiWriteBlockHDMI( TX_SLV0, AN_ADDR, 8, AN_KSV_Data );
	siiReadBlockHDMI( TX_SLV0, AN_ADDR, 8, AN_KSV_Data );
#endif
#if 1
	for(i=0;i<=7;++i)
	{
		DEBUG_PRINTK("HDCP TX AN[%d]=%x\n",i,AN_KSV_Data[i]);
	}
#endif
	DEBUG_PRINTK("----------------HDCP Write AN to RX----------------------------\n");
	MDDCBlockWriteHDCPRX( 8, DDC_AN_ADDR, AN_KSV_Data ); // Write AN to RX
	if (EDID_ERROR) return NO_ACK_FROM_HDCP_DEV;

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	// Exchange KSVs values
	siiReadBlockHDMI( TX_SLV0, AKSV_ADDR, 5, AN_KSV_Data );     // Read AKSV from TX
#if 1
	for(i=0;i<=4;++i)
	{
		DEBUG_PRINTK("HDCP TX AKSV[%d]=%x\n",i,AN_KSV_Data[i]);
	}
#endif

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	DEBUG_PRINTK("----------------HDCP Write AKSV to RX--------------------------\n");
	MDDCBlockWriteHDCPRX( 5, DDC_AKSV_ADDR, AN_KSV_Data ); // Write AKSV into RX
	if (EDID_ERROR) return NO_ACK_FROM_HDCP_DEV;

	n = 150;
	while(n--)
	{
		HPDStatus = siiTXHDCP_CheckHPDChanged();
		if (HPDStatus != HPD_NOT_CHANGED)
		{
			printk("----------------Return : HPD Changed -------------------------\n");
			return HPDStatus;
		}
		udelay(1000);
	}

	DEBUG_PRINTK("----------------HDCP Read BKSV From RX-------------------------\n");
	MDDCBlockReadHDCPRX( 5, DDC_BKSV_ADDR , AN_KSV_Data ); // Read BKSV from RX
	if (EDID_ERROR) return NO_ACK_FROM_HDCP_DEV;
	memcpy(BKSV_DATA, AN_KSV_Data, HDCP1X_KSV_SIZE);
#if 1
	for(i=0;i<=4;++i)
	{
		DEBUG_PRINTK("HDCP RX BKSV[%d]=%x\n",i, AN_KSV_Data[i]);
	}
#endif
	if( !CheckValidityHDCPDevice(AN_KSV_Data) )    // Check BKSV validity again for fixing HDMI-ATC UITA2000 reset BKSV issue
		return NO_DEVICE_WITH_HDCP_SLAVE_ADDR;  // No 20 ones and zeros

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	siiWriteBlockHDMI( TX_SLV0, BKSV_ADDR, 5, AN_KSV_Data ); // Write BKSV into TX / This writting also triggers R0 calculation
	if( IsBKSVError() ){
		return BKSV_ERROR; // If BKSV_ERROR is set, and TX will perform an authentication twice with a valid BKSV value.
	}

	// halDelayMS(100); // Delay for R0 calculation at least 100ms for HDCP spec.
	n = CNC_HDCP_RI_POLLS;
	while(!IsRiReady())
	{
		/* A missing transmitter response must not hold the control worker
		 * forever. Leave encryption disabled and report the existing R0
		 * failure; later task/HPD processing can retry or handle unplug.
		 */
		if (!--n)
			return R0s_ARE_MISSMATCH;
		DEBUG_PRINTK("HDCP wait Ri Ready\n");
		udelay(CNC_HDCP_RI_DELAY_US);
	}
	AreR0sMatch( &R0sMatch );
	if( !R0sMatch )
		return R0s_ARE_MISSMATCH;

	n = 20;
	while(n--)
	{
		HPDStatus = siiTXHDCP_CheckHPDChanged();
		if (HPDStatus != HPD_NOT_CHANGED)
		{
			printk("----------------Return : HPD Changed -------------------------\n");
			return HPDStatus;
		}
		udelay(1000);
	}

	MakeCopyM0(); //Copy An as M0 for SHA.

	HPDStatus = siiTXHDCP_CheckHPDChanged();
	if (HPDStatus != HPD_NOT_CHANGED)
		return HPDStatus;

	siiTXSetEncryption( ON );

	i = IsRepeater();
	if (EDID_ERROR) return NO_ACK_FROM_HDCP_DEV;
	if (i)   // here need to read Bcaps another time, because 1B-03 test start to time the WD here.
	{
		if (AssertedDSAuthPart2 == 0)
		{
			//gettimeofday(&tm_start_part2, NULL);
			tm_start_part2 = jiffies;

			// Initialize a 5s watch dog
			AssertedDSAuthPart2 = 1;   // HDCP authentication part 2(SHA) timeout is 5 sec according to the HDCP spec.
		}
		return REPEATER_AUTH_REQ;
	}
	else
	{
		return  AUTHENTICATED;
	}
}

int siiTXHDCP_GetAuthenticationPart2WDTime(void)
{
	unsigned long elapsed;
	unsigned int milliseconds;
	tm_now_part2 = jiffies;
	elapsed = tm_now_part2 - tm_start_part2;
	milliseconds = elapsed > msecs_to_jiffies(5000) ? 5001 : jiffies_to_msecs(elapsed);
	TimeOutForDSAuthPart2 = milliseconds;
	if (milliseconds > 5000 && DownStreamAuthState == REPEATER_AUTH_REQ)
		siiTXHDCP_RetryAuthentication();
	return milliseconds;
}

void siiTXHDCP_RetryAuthentication(void)
{
	AssertedDSAuthPart2 = 0;
	TimeOutForDSAuthPart2 = 0;
	siiTXSendCP_Packet(ON);
	siiTXSetEncryption(OFF);
	RiCheckInterruptMask(OFF);
	DownStreamAuthState = REQ_AUTHENTICATION;
}

//------------------------------------------------------------------------------
void siiTXHDCP_AuthenticationPart1( void )
{
	BYTE Mode;
	/* A new exchange must not inherit an earlier repeater's watchdog. */
	AssertedDSAuthPart2 = 0;
	TimeOutForDSAuthPart2 = 0;

	if( IsTXInHDMIMode() )
		Mode = HDMI_Mode;
	else
	{
		Mode = DVI_Mode;
		//printk("[SiITXHDCP.C](siiTXHDCP_Authentication1): Call siiTX_DVI_Init(). #1\n");
		//siiTX_DVI_Init();
	}

	siiTXSendCP_Packet( ON );
	siiTXSetEncryption( OFF );     //Must turn encryption off when AVMUTE


	if( Mode != HDMI_Mode )	 // Reinitialization in DVI mode, to make clear CP reset bit
	{
		//printk("[SiITXHDCP.C](siiTXHDCP_Authentication1): Call siiTX_DVI_Init(). #2\n");
		//siiTX_DVI_Init();
	}

	DownStreamAuthState = siiTXHDCP_Authentication();
	if (DownStreamAuthState == NO_ACK_FROM_HDCP_DEV) {
		siiTXSendCP_Packet(ON);
		siiTXSetEncryption(OFF);
		RiCheckInterruptMask(OFF);
	}
	printAuthState();

	if( (DownStreamAuthState == AUTHENTICATED)
			||(DownStreamAuthState == REPEATER_AUTH_REQ) )
	{
		siiTXSendCP_Packet( OFF );
		RiCheckInterruptMask( ON );
	}
}

////////////////////////////////////////////////////////////////////////////////
/**************************  Transmitter Software SHA  ****************************/
/**************** All rights reserved contains SHA1 code adapted from *****************/
/****************        http://www.di-mgt.com.au/src/sha1.c.txt        *****************/
///////////////////////////////////////////////////////////////////////////////
//------------------------------------------------------------------------------
static BYTE GetFIFOSize( void )
{
	BYTE BStatusReg = 0;
	MDDCBlockReadHDCPRX(1, DDC_BSTATUS1_ADDR, &BStatusReg);
	return BStatusReg & 0x7F;
}

//------------------------------------------------------------------------------
static void SHAInit( SHA_CTX  *shsInfo )
{
	// Set the h-vars to their initial values
	shsInfo->Digest[ 0 ] = h0init;
	shsInfo->Digest[ 1 ] = h1init;
	shsInfo->Digest[ 2 ] = h2init;
	shsInfo->Digest[ 3 ] = h3init;
	shsInfo->Digest[ 4 ] = h4init;

	// Initialise bit count
	shsInfo->byteCounter = 0;
	shsInfo->BStatusMXCounter = 0;
}

//------------------------------------------------------------------------------
static void LEndianBEndianConvert( BYTE * Number )
{
	BYTE TmpVal;

	TmpVal = Number[0];
	Number[0] = Number[3];
	Number[3] = TmpVal;

	TmpVal = Number[1];
	Number[1] = Number[2];
	Number[2] = TmpVal;
}

//------------------------------------------------------------------------------
static void StoreKSVBytes(SHA_CTX *sha, BYTE length, const BYTE *data)
{
	unsigned int index;
	for (index = 0; index < length && sha->byteCounter + index < CNC_HDCP_KSV_CACHE_BYTES; index++)
		KSV_BUF[sha->byteCounter + index] = data[index];
}

static BYTE GetKSVList( SHA_CTX  * Sha, WORD i ){
	BYTE Aux = 0;
	BYTE BufStatus;

	BufStatus = 0;

	for(Aux = 0; Aux < 16; Aux++) // clear data buffer
		Sha->Data[Aux]=0;
	// Check how many bytes remain to read
	// total number = KSV list (up to  5 * 127 = 635) +
	//                BStatus (2 bytes) +
	//                MX (8 bytes)
	i = i - Sha->byteCounter;   // Get how many bytes KSV list remain to receive
	Aux = 0;

	while( Aux < 16 ){
		if( i==0 ){  // no bytes remain in
			BufStatus = KSV_FINISHED;
			break;
		}
		else{
			if( i > 4 ){
				MDDCTakeBlockFromFIFO( 4, (BYTE *)&Sha->Data[Aux] );
				if (EDID_ERROR) return KSV_FINISHED;
				StoreKSVBytes(Sha, 4, (BYTE *)&Sha->Data[Aux]);
				/* Important to do the below copy before LE->BE conversion. */
				LEndianBEndianConvert((BYTE *)&Sha->Data[Aux]);
				Sha->byteCounter+=4;
				i-=4;
				if( i==0 ){ // no bytes remain in
					BufStatus = KSV_FINISHED;
					break;
				}
			}
			else{
				MDDCTakeBlockFromFIFO( i, (BYTE *)&Sha->Data[Aux] );
				if (EDID_ERROR) return KSV_FINISHED;
				StoreKSVBytes(Sha, i, (BYTE *)&Sha->Data[Aux]);
				/* Important to do the below copy before LE->BE conversion. */
				LEndianBEndianConvert((BYTE *)&Sha->Data[Aux]);
				Sha->byteCounter+=i;
				BufStatus = KSV_FINISHED;
				break;
			}
		}
		Aux++;
	}

	return BufStatus;
}

//------------------------------------------------------------------------------
static void SHSTransform( SHA_CTX  *sha ){
	unsigned int A, B, C, D, E, TEMP; /* SHA-1 requires 32-bit arithmetic. */
	BYTE i, s;

	A = sha->Digest[ 0 ];
	B = sha->Digest[ 1 ];
	C = sha->Digest[ 2 ];
	D = sha->Digest[ 3 ];
	E = sha->Digest[ 4 ];

	for( i = 0; i<80; i++ ){
		s = i & 15;
		if( i>=16 ){
			sha->Data[s]= sha->Data[(s+13)&15]^sha->Data[(s+8)&15]^sha->Data[(s+2)&15]^sha->Data[s];
			sha->Data[s]= (sha->Data[s]<<1)|(sha->Data[s]>>31);
		}
		TEMP = ((A<<5)|(A>>27)) + E + sha->Data[s];
		if( i<=19 ){
			TEMP+=K1;
			TEMP+=f1(B,C,D);
		}
		else if( i<=39 ){
			TEMP+=K2;
			TEMP+=f2(B,C,D);
		}
		else if( i<=59 ){
			TEMP+=K3;
			TEMP+=f3(B,C,D);
		}
		else{
			TEMP+=K4;
			TEMP+=f4(B,C,D);
		}
		E = D;
		D = C;
		C = (B<<30)|(B>>2);
		B = A;
		A = TEMP;
	}

	// Build message digest
	sha->Digest[ 0 ] += A;
	sha->Digest[ 1 ] += B;
	sha->Digest[ 2 ] += C;
	sha->Digest[ 3 ] += D;
	sha->Digest[ 4 ] += E;
}

//------------------------------------------------------------------------------
static BYTE GetByteBStatusMX( BYTE Addr ){
	BYTE Data[2] = { 0, 0 };
	if (EDID_ERROR) return 0;

	if( Addr <2 ){ // Read B Status
		MDDCBlockReadHDCPRX( 2, DDC_BSTATUS1_ADDR, Data );
		return Data[Addr];
	}
	else          //MX
		return MX_TX[Addr-2];
}

//------------------------------------------------------------------------------
static BYTE GetBStatusMX( SHA_CTX  * Sha )
{
	BYTE i, bytePos;

	if( (Sha->byteCounter&0x0003F)== 0 ) // New data frame
		for(i = 0; i < 16; i++)           // clear data buffer
			Sha->Data[i]=0;

	bytePos = (BYTE)Sha->byteCounter&0x0003;   // get posstion in SHA word
	i = (BYTE)((Sha->byteCounter&0x0003F)>>2); // get SHA's word address
	if( bytePos == 1 ){
		Sha->Data[i] |= ((DWORD)GetByteBStatusMX(Sha->BStatusMXCounter)<<16);
		Sha->BStatusMXCounter++;
		Sha->byteCounter++;
		if( Sha->BStatusMXCounter!=BSTATMX_SIZE ){
			Sha->Data[i] |= ((DWORD)GetByteBStatusMX(Sha->BStatusMXCounter)<<8);
			Sha->BStatusMXCounter++;
			Sha->byteCounter++;
		}
		if( Sha->BStatusMXCounter!=BSTATMX_SIZE ){
			Sha->Data[i] |= (DWORD)GetByteBStatusMX( Sha->BStatusMXCounter);
			Sha->BStatusMXCounter++;
			Sha->byteCounter++;
		}
	}
	if( bytePos == 2 ){
		Sha->Data[i] |= ((DWORD)GetByteBStatusMX( Sha->BStatusMXCounter)<<8);
		Sha->BStatusMXCounter++;
		Sha->byteCounter++;
		if( Sha->BStatusMXCounter ){
			Sha->Data[i] |= (DWORD)GetByteBStatusMX( Sha->BStatusMXCounter);
			Sha->BStatusMXCounter++;
			Sha->byteCounter++;
		}
	}
	if( bytePos == 3 ){
		Sha->Data[i] |= (DWORD)GetByteBStatusMX( Sha->BStatusMXCounter);
		Sha->BStatusMXCounter++;
		Sha->byteCounter++;
	}
	if( bytePos !=0 )
		i++;

	while( i < 16 ){
		if( Sha->BStatusMXCounter==BSTATMX_SIZE ){ // no bytes remain in
			return BSTATMX_FINISHED;
		}
		else{
			Sha->Data[i] |= ((DWORD)GetByteBStatusMX(Sha->BStatusMXCounter)<<24);
			Sha->byteCounter++;
			Sha->BStatusMXCounter++;
			if( Sha->BStatusMXCounter==BSTATMX_SIZE ){// no bytes remain in
				return BSTATMX_FINISHED;
			}
			else{
				Sha->Data[i]|= ((DWORD)GetByteBStatusMX(Sha->BStatusMXCounter)<<16);
				Sha->byteCounter++;
				Sha->BStatusMXCounter++;
				if( Sha->BStatusMXCounter==BSTATMX_SIZE ){// no bytes remain in
					return BSTATMX_FINISHED;
				}
				else{
					Sha->Data[i] |= ((DWORD)GetByteBStatusMX( Sha->BStatusMXCounter)<<8);
					Sha->byteCounter++;
					Sha->BStatusMXCounter++;
					if( Sha->BStatusMXCounter==BSTATMX_SIZE ){// no bytes remain in
						return BSTATMX_FINISHED;
					}
					else{
						Sha->Data[i] |= (DWORD)GetByteBStatusMX( Sha->BStatusMXCounter);
						Sha->byteCounter ++;
						Sha->BStatusMXCounter++;
					}
				}
			}
		}
		i++;
	}

	return    BSTATMX_PULLED;
}

//------------------------------------------------------------------------------
static BYTE PlacePadBitCounter( SHA_CTX * Sha ){
	BYTE i, bytePos;
	BYTE Status;

	bytePos = (BYTE)Sha->byteCounter&0x0003;   // get posstion in SHA word
	i = (BYTE)((Sha->byteCounter&0x0003F)>>2); // get SHA's word address

	if( bytePos == 0 )
		Sha->Data[i]|=0x80000000;
	else if( bytePos == 1 )
		Sha->Data[i]|=0x00800000;
	else if( bytePos == 2 )
		Sha->Data[i]|=0x00008000;
	else if( bytePos == 3 )
		Sha->Data[i]|=0x00000080;
	Status = PADED;
	if( ((Sha->byteCounter & 0x3f)>>2)< 14 ){
		Sha->Data[15] = Sha->byteCounter*8;
		Status =  END_PLACED;
	}
	return Status;
}

//------------------------------------------------------------------------------
static void PlaceBitCounter( SHA_CTX * Sha )
{
	BYTE i;

	for(i = 0; i < 16; i++) // clear data buffer
		Sha->Data[i]=0;
	Sha->Data[15] = Sha->byteCounter*8;
}

//------------------------------------------------------------------------------
static BOOL CompareVi( SHA_CTX  * Sha )
{
	unsigned int VPrime = 0;
	BOOL Result = TRUE;
	BYTE i;

	MDDCInitReadBlockFromFIFO( DDC_V_ADDR, 20 );
	for( i = 0; i < 5; i ++ ){
		MDDCTakeBlockFromFIFO(4, (BYTE *)&VPrime);
		if (EDID_ERROR) return FALSE;
		//LEndianBEndianConvert((BYTE *)&VPrime);
		if( Sha->Digest[i] != VPrime ){
			Result = FALSE;
			break;
		}
	}
	if (Result) {
		CompleteFIFORead();
		if (EDID_ERROR) return FALSE;
	}
	return Result;
}

//------------------------------------------------------------------------------
BYTE SHAHandler( void )
{
	BYTE HPDStatus;
	SHA_CTX  sha;
	BYTE BufStatus;
	WORD KSVSize;

	if( DownStreamAuthState == REQ_SHA_CALC ){
		for (KSVSize = 0; KSVSize < CNC_HDCP_KSV_CACHE_BYTES; KSVSize++)
			KSV_BUF[KSVSize] = 0;
		KSVSize =  GetFIFOSize()*5;         //Get FIFO size (number of KSV) /// // Must be done BEFORE reading KSV FIFO!!! - 8/24/07
		if (EDID_ERROR) goto ddc_failed;

		if( KSVSize ){
			MDDCInitReadBlockFromFIFO( DDC_KSV_FIFO_ADDR, KSVSize );
		}

		SHAInit( &sha );
		for (;;) {
			BufStatus = GetKSVList(&sha, KSVSize);
			if (EDID_ERROR) goto ddc_failed;
			if (BufStatus != KSV_PULLED) break;
			SHSTransform( &sha );
		}
		if (KSVSize) {
			CompleteFIFORead();
			if (EDID_ERROR) goto ddc_failed;
		}
		/* A final complete KSV block must be transformed before the
		 * Bstatus/M0 helper clears the buffer for the following block.
		 */
		if (sha.byteCounter && !(sha.byteCounter & 63))
			SHSTransform(&sha);

		BufStatus = GetBStatusMX(&sha);
		if (EDID_ERROR) goto ddc_failed;
		if( BSTATMX_PULLED==BufStatus ){	/// Got here if less than 512 bits that were left in FIFO were just read into buffer,
			SHSTransform( &sha );					       /// meaning that the buffer has room for more data. Now attempt to copy  into the
			/// same buffer the 2 bytes of BStatus and 8 of MX. if BSTATMX_PULLED, it means that
			/// the last KSV's + BSttus + MX exceeded 512 bit. Transform W/O padding.
			GetBStatusMX( &sha );		      /// Now get the leftovers of KSV BStatus and MX. Will never reach 14 DWords. Must pad.
			if (EDID_ERROR) goto ddc_failed;
			PlacePadBitCounter( &sha );	      /// Pad down to DWord 14. Store length in DWord 15.
			SHSTransform( &sha );		      /// Hash this very last block after padding it.
		} else {
			BufStatus = PlacePadBitCounter( &sha );
			SHSTransform( &sha );
			if( BufStatus != END_PLACED ){
				PlaceBitCounter(&sha);
				SHSTransform(&sha);
			}
		}

		HPDStatus = siiTXHDCP_CheckHPDChanged();
		if (HPDStatus != HPD_NOT_CHANGED)
			return HPDStatus;

		BufStatus = CompareVi(&sha);
		if (EDID_ERROR) goto ddc_failed;
		if( BufStatus ){
			RiCheckInterruptMask( ON );
			return AUTHENTICATED;
		}
		else {
			siiTXSendCP_Packet(ON);
			siiTXSetEncryption(OFF);
			RiCheckInterruptMask(OFF);
			return FAILED_ViERROR;
		}
	}

	return AUTHENTICATED; //should not be there. Ma Jia add this for avoid compile warnning.
ddc_failed:
	siiTXSendCP_Packet(ON);
	siiTXSetEncryption(OFF);
	RiCheckInterruptMask(OFF);
	return NO_ACK_FROM_HDCP_DEV;
}

#ifdef REPEATER_SUPPORT
static inline void endian_swap_5B_data(BYTE *data)
{
	BYTE tmp[HDCP1X_KSV_SIZE];
	int i,j;
	for ( i=0, j=(HDCP1X_KSV_SIZE-1); i < HDCP1X_KSV_SIZE; i++, j-- )
	{
		tmp[i] = data[j];
	}
	memcpy(data, tmp, HDCP1X_KSV_SIZE);
}

void convert_receiverid_format_2_to_1x(BYTE *receiver_id)
{
	endian_swap_5B_data(receiver_id);
}

void convert_receiverid_format_1x_to_2(BYTE *hdcp1x_bksv)
{
	endian_swap_5B_data(hdcp1x_bksv);
}

int getHDCP1xDownstreamInfo(unsigned char *receiver_id_list)
{
	struct timeval tm_start;
	struct timeval tm_now;
	unsigned int TimeTaken;
	int noOfReattempt=0;

	hdcp1xInitiatedFromSource = 0;
	gettimeofday(&tm_start, NULL);

	//udelay(150000);
	/* Reattempt HDCP 1.x authentication till we receive fresh request from Source or timeout period elapse.
	 * This Logic will improve end-end time taken to perform HDCP authentication */
	while(si_hdmi_tx_hdcp_get_downstream_info(receiver_id_list) != AUTHENTICATED)
	{
		gettimeofday(&tm_now, NULL);
		TimeTaken = ((tm_now.tv_sec - tm_start.tv_sec) * 1000 + (tm_now.tv_usec - tm_start.tv_usec) / 1000);
		if (hdcp1xInitiatedFromSource || (TimeTaken > HDCP1X_RETRY_TIMEOUT))
		{
			break;
		}
		//DownStreamAuthState = REQ_AUTHENTICATION;
		mdelay(200);
		noOfReattempt++;
		printk("HDCP 1.x auth status polled : %d time\n", noOfReattempt);
	}
	return 0;
}

int setHDCP1xAuthState (char state)
{
	DEBUG_PRINTK ("TRIGGER HDCP 1.x AUTHENTICATION.\n");
	hdcp1xInitiatedFromSource = 1;
	DownStreamAuthState = state;

	return 0;
}
#endif

int si_hdmi_tx_hdcp_get_downstream_info(unsigned char *receiver_id_list)
{
	downstream_info_ksv_list_t result;
	BYTE caps = 0, status[2] = { 0, 0 };
	unsigned int index, byte;
	if (!receiver_id_list) return NO_ACK_FROM_HDCP_DEV;
	memset(receiver_id_list, 0, sizeof(result));
	if (DownStreamAuthState != AUTHENTICATED) return DownStreamAuthState;
	memset(&result, 0, sizeof(result));
	MDDCBlockReadHDCPRX(1, DDC_BCAPS_ADDR, &caps);
	if (EDID_ERROR) goto failed;
	for (byte = 0; byte < HDCP1X_KSV_SIZE; byte++)
		result.bksv[byte] = BKSV_DATA[HDCP1X_KSV_SIZE - 1 - byte];
	if (caps & DDC_BIT_REPEATER) {
		MDDCBlockReadHDCPRX(2, DDC_BSTATUS1_ADDR, status);
		if (EDID_ERROR) goto failed;
		if ((status[0] & DDC_BIT_BSTATUS1_DEV_EXC) || (status[1] & DDC_BIT_BSTATUS2_CAS_EXC)) {
			siiTXHDCP_RetryAuthentication();
			return REQ_AUTHENTICATION;
		}
		result.rptr_dev_cnt = status[0] & DDC_BIT_BSTATUS1_DEV_COUNT;
		if (result.rptr_dev_cnt > MAX_HDCP1X_KSV) return FAILED_ViERROR;
		result.rptr_depth = status[1] & DDC_BIT_BSTATUS2_DEV_DEPTH;
		for (index = 0; index < result.rptr_dev_cnt * HDCP1X_KSV_SIZE; index += HDCP1X_KSV_SIZE)
			for (byte = 0; byte < HDCP1X_KSV_SIZE; byte++)
				result.ksv_list[index + byte] = KSV_BUF[index + HDCP1X_KSV_SIZE - 1 - byte];
	}
	if (DownStreamAuthState != AUTHENTICATED) return DownStreamAuthState;
	memcpy(receiver_id_list, &result, sizeof(result));
	return DownStreamAuthState;
failed:
	siiTXHDCP_RetryAuthentication();
	return NO_ACK_FROM_HDCP_DEV;
}
