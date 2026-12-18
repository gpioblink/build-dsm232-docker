// SPDX-License-Identifier: GPL-2.0-only
/* Reuse the native timing tables and pure mode conversion in the SDK.
 * Hardware control remains in libcstvout. No device calls or success stubs.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
#include "../overlay/drivers/celestial/hdmi/SiIVRTables.c"
#include "../overlay/drivers/celestial/hdmi/SiITX.h"
#include "../overlay/drivers/celestial/hdmi/cnc-hdmi-cec-edid.h"
#include "../overlay/drivers/celestial/hdmi/SiITXHDCP.h"
#include "../overlay/drivers/celestial/hdmi/cnc-hdmi-ddc.h"
#include "../overlay/drivers/celestial/hdmi/cnc-hdmi-edid.h"
#include "../overlay/drivers/celestial/hdmi/cnc-hdmi-dvi.h"
#include "../overlay/drivers/celestial/hdmi/SiITXDefs.h"
#include "../overlay/drivers/celestial/hdmi/cnc-hdmi-auth.h"
/* init also preloads this object for programs which do not use libcstvout.
 * A weak reference lets those programs load normally, without adding SDK
 * library constructors or device opens to their dependency tree.
 */
extern siiTXParameter siiTX __attribute__((weak));
extern unsigned int PictureAspectRatio __attribute__((weak));
/* Exact three-byte SDK EDID_Data ABI; do not define a second state object. */
extern unsigned char EDID_Data[3] __attribute__((weak));
extern unsigned short SI_CecGetDevicePA(void) __attribute__((weak));
extern void SI_CecSetDevicePA(unsigned short) __attribute__((weak));
extern TmpDType TmpD __attribute__((weak));
extern unsigned char EDID_ERROR __attribute__((weak));
extern unsigned char hlReadByte_8BA(unsigned char, unsigned char) __attribute__((weak));
extern unsigned char hlWriteByte_8BA(unsigned char, unsigned char, unsigned char) __attribute__((weak));
extern void siiReadBlockHDMI(unsigned char, unsigned char, unsigned char, unsigned char *) __attribute__((weak));
extern void siiWriteBlockHDMI(unsigned char, unsigned char, unsigned char, unsigned char *) __attribute__((weak));
extern void siiTXSendCP_Packet(unsigned char) __attribute__((weak));
extern void siiTXSetEncryption(unsigned char) __attribute__((weak));
extern int usleep(unsigned int) __attribute__((weak));
extern unsigned char *EDID_Raw_Data __attribute__((weak));
extern int EDID_Raw_Data_Length __attribute__((weak));
extern void *malloc(unsigned int) __attribute__((weak));
extern void free(void *) __attribute__((weak));
extern unsigned char DownStreamAuthState __attribute__((weak));
extern void siiTXHardwareReset(void) __attribute__((weak));
extern void siiTXSetToHDMIMode(unsigned char) __attribute__((weak));
extern void siiTXWakeUp(unsigned char) __attribute__((weak));
extern void siiTX_SW_Reset(void) __attribute__((weak));
extern void siiTXDEconfig(void) __attribute__((weak));
extern void siiTXSetVideoPath(void) __attribute__((weak));
extern unsigned char siiTX_TMDS_Setup(unsigned char) __attribute__((weak));
extern void siiInitDVIInterruptMasks(void) __attribute__((weak));
extern void MDDCBlockReadHDCPRX(unsigned char, unsigned char, unsigned char *) __attribute__((weak));
extern void RiCheckInterruptMask(unsigned char) __attribute__((weak));
extern int gettimeofday(void *, void *) __attribute__((weak));
_Static_assert(sizeof(siiTXParameter) == 16, "SDK state ABI changed");
_Static_assert(sizeof(VModeInfoType) == 40, "SDK timing ABI changed");
_Static_assert(sizeof(MDDCType) == 20 && __builtin_offsetof(MDDCType, Cmd) == 6 &&
               __builtin_offsetof(MDDCType, PData) == 8, "SDK DDC ABI changed");
_Static_assert(sizeof(SHA_CTX) == 88, "SDK SHA arithmetic/layout changed");
_Static_assert(sizeof(downstream_info_ksv_list_t) == 164 && sizeof(int) == 4,
               "SDK downstream information/time ABI changed");
#include "cnc-sdk-change-mode.h"
void ChangeInitVideoMode(unsigned int mode)
{
    siiTXParameter *state = &siiTX;
    unsigned int *aspect = &PictureAspectRatio;
    void *scope = 0;

    if (!state || !aspect) {
        /* A weak data relocation resolved to zero at process startup stays
         * zero after dlopen. RTLD_DEFAULT also cannot see RTLD_LOCAL SDK
         * dependencies. Search the caller's existing load scope instead.
         * NOLOAD avoids loading a new object or running new constructors;
         * its balanced reference protects the state through this update.
         */
        Dl_info caller;
        if (!dladdr(__builtin_return_address(0), &caller) || !caller.dli_fname)
            __builtin_trap();
        scope = dlopen(caller.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
        if (!scope) __builtin_trap();
        if (!state) state = dlsym(scope, "siiTX");
        if (!aspect) aspect = dlsym(scope, "PictureAspectRatio");
        if (!state || !aspect) {
            dlclose(scope);
            __builtin_trap();
        }
    }
    cnc_sdk_change_mode(state, mode);
    if (state->is_first_time == 1 && mode >= 1 && mode <= 29)
        *aspect = cnc_hdmi_initial_aspect(mode);
    if (scope) dlclose(scope);
}

unsigned char Parse861CEC(unsigned char *data)
{
    struct cnc_hdmi_cec_address address;
    unsigned char *state = EDID_Data;
    unsigned short (*get_address)(void) = SI_CecGetDevicePA;
    void (*set_address)(unsigned short) = SI_CecSetDevicePA;
    void *scope = 0;

    if (cnc_hdmi_parse_cec(data, &address)) return 255;
    if (!state || !get_address || !set_address) {
        Dl_info caller;
        if (!dladdr(__builtin_return_address(0), &caller) || !caller.dli_fname)
            __builtin_trap();
        scope = dlopen(caller.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
        if (!scope) __builtin_trap();
        if (!state) state = dlsym(scope, "EDID_Data");
        if (!get_address) get_address = dlsym(scope, "SI_CecGetDevicePA");
        if (!set_address) set_address = dlsym(scope, "SI_CecSetDevicePA");
        if (!state || !get_address || !set_address) {
            dlclose(scope);
            __builtin_trap();
        }
    }
    state[2] = address.hdmi;
    if (address.hdmi) {
        state[0] = address.physical >> 8;
        state[1] = address.physical;
        if (get_address() != address.physical) set_address(address.physical);
    }
    if (scope) dlclose(scope);
    return 0;
}

struct cnc_sdk_ddc {
    struct cnc_hdmi_ddc_io io;
    unsigned char *error;
    TmpDType *temporary;
    void *scope;
};

static void cnc_sdk_ddc_resolve(struct cnc_sdk_ddc *ctx, void *caller_address)
{
    ctx->io.read_byte = hlReadByte_8BA;
    ctx->io.write_byte = hlWriteByte_8BA;
    ctx->io.read_block = siiReadBlockHDMI;
    ctx->io.write_block = siiWriteBlockHDMI;
    ctx->io.sleep_us = usleep;
    /* The pinned SDK binary uses 1200-us FIFO waits; the kernel source uses
     * 2000 us. Preserve each owner's existing delay, verified separately.
     */
    ctx->io.poll_delay_us = 1200;
    ctx->io.send_cp = siiTXSendCP_Packet;
    ctx->io.encryption = siiTXSetEncryption;
    ctx->error = &EDID_ERROR;
    ctx->temporary = &TmpD;
    ctx->scope = 0;
    if (ctx->io.read_byte && ctx->io.write_byte && ctx->io.read_block &&
        ctx->io.write_block && ctx->io.sleep_us && ctx->io.send_cp &&
        ctx->io.encryption && ctx->error && ctx->temporary) return;
    Dl_info caller, owner;
    if (dladdr(caller_address, &caller) && caller.dli_fname &&
        dladdr(cnc_sdk_ddc_resolve, &owner) && caller.dli_fbase != owner.dli_fbase)
        ctx->scope = dlopen(caller.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
    /* The old loader cannot attribute every address in the added RX guard
     * segment, or a tail call may return into this shim. Both still need
     * the already-loaded pinned SDK's state and helpers.
     * NOLOAD never brings that SDK into an unrelated process.
     */
    if (!ctx->scope) ctx->scope = dlopen("libcstvout.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!ctx->scope) __builtin_trap();
#define CNC_DDC_RESOLVE(member, symbol) do { \
    if (!ctx->member) ctx->member = dlsym(ctx->scope, symbol); \
    if (!ctx->member) { dlclose(ctx->scope); __builtin_trap(); } \
} while (0)
    CNC_DDC_RESOLVE(io.read_byte, "hlReadByte_8BA");
    CNC_DDC_RESOLVE(io.write_byte, "hlWriteByte_8BA");
    CNC_DDC_RESOLVE(io.read_block, "siiReadBlockHDMI");
    CNC_DDC_RESOLVE(io.write_block, "siiWriteBlockHDMI");
    CNC_DDC_RESOLVE(io.sleep_us, "usleep");
    CNC_DDC_RESOLVE(io.send_cp, "siiTXSendCP_Packet");
    CNC_DDC_RESOLVE(io.encryption, "siiTXSetEncryption");
    CNC_DDC_RESOLVE(error, "EDID_ERROR");
    CNC_DDC_RESOLVE(temporary, "TmpD");
#undef CNC_DDC_RESOLVE
}

void BlockRead_MDDC(MDDCType *command, unsigned char *data)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    *ctx.error = cnc_hdmi_ddc_read(&ctx.io, (unsigned char *)command, data) ? 1 : 0;
    if (ctx.scope) dlclose(ctx.scope);
}

void BlockWrite_MDDC(MDDCType *command)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    ctx.io.poll_delay_us = 2000; /* Both original owners use 2-ms write waits. */
    *ctx.error = cnc_hdmi_ddc_write(&ctx.io, (unsigned char *)command,
        command ? command->PData : 0) ? 1 : 0;
    if (ctx.scope) dlclose(ctx.scope);
}

void MDDCInitReadBlockFromFIFO(unsigned char address, unsigned short length)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    *ctx.error = cnc_hdmi_ddc_fifo_begin(&ctx.io, (unsigned char *)&ctx.temporary->MDDC,
        address, length) ? 1 : 0;
    if (ctx.scope) dlclose(ctx.scope);
}

void MDDCTakeBlockFromFIFO(unsigned char length, unsigned char *data)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    if (!*ctx.error) *ctx.error = cnc_hdmi_ddc_fifo_take(&ctx.io, length, data) ? 1 : 0;
    if (ctx.scope) dlclose(ctx.scope);
}

static void cnc_sdk_fifo_finish(void)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    if (!*ctx.error) *ctx.error = cnc_hdmi_ddc_fifo_finish(&ctx.io) ? 1 : 0;
    if (ctx.scope) dlclose(ctx.scope);
}

#include "cnc-sdk-sha.h"
unsigned char SHAHandler(void)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    if (!ctx.scope) ctx.scope = dlopen("libcstvout.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!ctx.scope) __builtin_trap();
    struct cnc_hdmi_sha_ops io;
    io.begin = MDDCInitReadBlockFromFIFO;
    io.take = MDDCTakeBlockFromFIFO;
    io.finish = cnc_sdk_fifo_finish;
    io.send_cp = ctx.io.send_cp;
    io.encryption = ctx.io.encryption;
    io.error = ctx.error;
#define CNC_SHA_RESOLVE(member, symbol) do { \
    io.member = dlsym(ctx.scope, symbol); \
    if (!io.member) { dlclose(ctx.scope); __builtin_trap(); } \
} while (0)
    CNC_SHA_RESOLVE(read_rx, "MDDCBlockReadHDCPRX");
    CNC_SHA_RESOLVE(hpd, "siiTXHDCP_CheckHPDChanged");
    CNC_SHA_RESOLVE(interrupts, "RiCheckInterruptMask");
    CNC_SHA_RESOLVE(state, "DownStreamAuthState");
    CNC_SHA_RESOLVE(mx, "MX_TX");
    CNC_SHA_RESOLVE(cache, "KSV_BUF");
#undef CNC_SHA_RESOLVE
    unsigned char result = cnc_sdk_sha_SHAHandler(&io);
    dlclose(ctx.scope);
    return result;
}

struct cnc_sdk_repeater {
    struct cnc_sdk_ddc ddc;
    struct cnc_hdmi_repeater_ops io;
};
static void cnc_sdk_repeater_resolve(struct cnc_sdk_repeater *ctx, void *caller)
{
    cnc_sdk_ddc_resolve(&ctx->ddc, caller);
    if (!ctx->ddc.scope) ctx->ddc.scope = dlopen("libcstvout.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!ctx->ddc.scope) __builtin_trap();
    ctx->io.send_cp=ctx->ddc.io.send_cp;ctx->io.encryption=ctx->ddc.io.encryption;
    ctx->io.error=ctx->ddc.error;
#define CNC_RPTR_RESOLVE(member, symbol) do { \
    ctx->io.member=dlsym(ctx->ddc.scope,symbol); \
    if (!ctx->io.member) { dlclose(ctx->ddc.scope); __builtin_trap(); } \
} while (0)
    CNC_RPTR_RESOLVE(read_rx,"MDDCBlockReadHDCPRX");
    CNC_RPTR_RESOLVE(interrupts,"RiCheckInterruptMask");
    CNC_RPTR_RESOLVE(state,"DownStreamAuthState");
    CNC_RPTR_RESOLVE(asserted,"AssertedDSAuthPart2");
    CNC_RPTR_RESOLVE(timeout,"TimeOutForDSAuthPart2");
    CNC_RPTR_RESOLVE(bksv,"BKSV_DATA");
    CNC_RPTR_RESOLVE(cache,"KSV_BUF");
#undef CNC_RPTR_RESOLVE
}
#include "cnc-sdk-repeater.h"
void siiTXHDCP_AuthenticationPart1(void)
{
    struct cnc_sdk_repeater ctx;
    cnc_sdk_repeater_resolve(&ctx,__builtin_return_address(0));
    void (*authenticate)(void)=dlsym(ctx.ddc.scope,"siiTXHDCP_AuthenticationPart1");
    if (!authenticate || authenticate==siiTXHDCP_AuthenticationPart1) {
        dlclose(ctx.ddc.scope);__builtin_trap();
    }
    *ctx.io.asserted=0;*ctx.io.timeout=0;
    authenticate();dlclose(ctx.ddc.scope);
}
unsigned char CheckFIFOReady(void)
{
    struct cnc_sdk_repeater ctx;
    cnc_sdk_repeater_resolve(&ctx,__builtin_return_address(0));
    unsigned char result=cnc_sdk_repeater_CheckFIFOReady(&ctx.io);
    dlclose(ctx.ddc.scope);return result;
}
unsigned char CheckEXCEEDED(void)
{
    struct cnc_sdk_repeater ctx;
    cnc_sdk_repeater_resolve(&ctx,__builtin_return_address(0));
    unsigned char result=cnc_sdk_repeater_CheckEXCEEDED(&ctx.io);
    dlclose(ctx.ddc.scope);return result;
}
int si_hdmi_tx_hdcp_get_downstream_info(unsigned char *result)
{
    struct cnc_sdk_repeater ctx;
    cnc_sdk_repeater_resolve(&ctx,__builtin_return_address(0));
    int state=cnc_sdk_repeater_si_hdmi_tx_hdcp_get_downstream_info(&ctx.io,result);
    dlclose(ctx.ddc.scope);return state;
}
int siiTXHDCP_GetAuthenticationPart2WDTime(void)
{
    struct cnc_sdk_repeater ctx;
    int now[2]={0,0},start[2];
    cnc_sdk_repeater_resolve(&ctx,__builtin_return_address(0));
    int (*clock_read)(void *,void *)=gettimeofday;
    if (!clock_read) clock_read=dlsym(ctx.ddc.scope,"gettimeofday");
    if (!clock_read) { dlclose(ctx.ddc.scope); __builtin_trap(); }
    /* prepare-hdmi verifies these private timeval offsets in the pinned
     * original watchdog body. The anchor is the loader-resolved SDK object.
     */
    memcpy(start,ctx.io.state+CNC_HDCP_SDK_PART2_START_OFFSET,sizeof(start));
    unsigned int elapsed=clock_read(now,0)?5001:
        cnc_hdmi_part2_timeval(start[0],start[1],now[0],now[1]);
    memcpy(ctx.io.state+CNC_HDCP_SDK_PART2_NOW_OFFSET,now,sizeof(now));
    *ctx.io.timeout=elapsed;
    if (elapsed>5000 && *ctx.io.state==REPEATER_AUTH_REQ)
        cnc_sdk_repeater_siiTXHDCP_RetryAuthentication(&ctx.io);
    dlclose(ctx.ddc.scope);return elapsed;
}

#include "cnc-sdk-ri-match.h"
void AreR0sMatch(unsigned char *match)
{
    struct cnc_sdk_ddc ctx;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    struct cnc_hdmi_ri_ops io = {
        .read_rx = MDDCBlockReadHDCPRX, .read_block = ctx.io.read_block,
        .send_cp = ctx.io.send_cp, .encryption = ctx.io.encryption,
        .interrupts = RiCheckInterruptMask, .error = ctx.error,
    };
    if (!io.read_rx || !io.interrupts) {
        if (!ctx.scope) {
            Dl_info caller;
            if (!dladdr(__builtin_return_address(0), &caller) || !caller.dli_fname) __builtin_trap();
            ctx.scope = dlopen(caller.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
            if (!ctx.scope) __builtin_trap();
        }
        if (!io.read_rx) io.read_rx = dlsym(ctx.scope, "MDDCBlockReadHDCPRX");
        if (!io.interrupts) io.interrupts = dlsym(ctx.scope, "RiCheckInterruptMask");
        if (!io.read_rx || !io.interrupts) { dlclose(ctx.scope); __builtin_trap(); }
    }
    cnc_sdk_ri_match(&io, match);
    if (ctx.scope) dlclose(ctx.scope);
}

unsigned char BlockReadEDID(unsigned char count, unsigned char address, unsigned char *data)
{
    struct cnc_sdk_ddc ctx;
    if (!count) return 0;
    cnc_sdk_ddc_resolve(&ctx, __builtin_return_address(0));
    if (!data) {
        *ctx.error = 1;
    } else {
        unsigned char *header = (unsigned char *)&ctx.temporary->MDDC;
        header[0] = 0xa0;
        header[1] = ctx.io.read_byte(0x39, 0xee);
        header[2] = address;
        header[3] = count;
        header[4] = header[5] = 0;
        header[6] = header[1] ? 4 : 2;
        *ctx.error = cnc_hdmi_ddc_read(&ctx.io, header, data) ? 1 : 0;
    }
    unsigned char error = *ctx.error;
    if (ctx.scope) dlclose(ctx.scope);
    return error ? 1 : 0;
}

struct cnc_sdk_edid {
    struct cnc_sdk_ddc ddc;
    unsigned char **raw;
    int *length;
    siiTXParameter *state;
    unsigned char *cec;
    unsigned short (*get_pa)(void);
    void (*set_pa)(unsigned short);
    void *(*allocate)(unsigned int);
    void (*release)(void *);
};

static int cnc_sdk_edid_read(void *context, unsigned int block, unsigned char *data)
{
    struct cnc_sdk_edid *ctx = context;
    unsigned char *header = (unsigned char *)&ctx->ddc.temporary->MDDC;
    if (ctx->ddc.io.write_byte(0x39, 0xee, block / 2)) return 1;
    header[0] = 0xa0;
    header[1] = ctx->ddc.io.read_byte(0x39, 0xee);
    header[2] = (block & 1) * 128;
    header[3] = 128;
    header[4] = header[5] = 0;
    header[6] = header[1] ? 4 : 2;
    *ctx->ddc.error = cnc_hdmi_ddc_read(&ctx->ddc.io, header, data) ? 1 : 0;
    return *ctx->ddc.error;
}

static void *cnc_sdk_edid_allocate(void *context, unsigned int length)
{
    return ((struct cnc_sdk_edid *)context)->allocate(length);
}

static void cnc_sdk_edid_release(void *context, void *data)
{
    ((struct cnc_sdk_edid *)context)->release(data);
}

static int cnc_sdk_edid_reset(void *context)
{
    return ((struct cnc_sdk_edid *)context)->ddc.io.write_byte(0x39, 0xee, 0);
}

void EDIDProcessing(void)
{
    struct cnc_sdk_edid ctx;
    cnc_sdk_ddc_resolve(&ctx.ddc, __builtin_return_address(0));
    ctx.raw = &EDID_Raw_Data; ctx.length = &EDID_Raw_Data_Length;
    ctx.state = &siiTX; ctx.cec = EDID_Data;
    ctx.get_pa = SI_CecGetDevicePA; ctx.set_pa = SI_CecSetDevicePA;
    ctx.allocate = malloc; ctx.release = free;
    if (!ctx.raw || !ctx.length || !ctx.state || !ctx.cec || !ctx.get_pa ||
        !ctx.set_pa || !ctx.allocate || !ctx.release) {
        if (!ctx.ddc.scope) {
            Dl_info caller;
            if (!dladdr(__builtin_return_address(0), &caller) || !caller.dli_fname)
                __builtin_trap();
            ctx.ddc.scope = dlopen(caller.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
            if (!ctx.ddc.scope) __builtin_trap();
        }
#define CNC_EDID_RESOLVE(member, symbol) do { \
    if (!ctx.member) ctx.member = dlsym(ctx.ddc.scope, symbol); \
    if (!ctx.member) { dlclose(ctx.ddc.scope); __builtin_trap(); } \
} while (0)
        CNC_EDID_RESOLVE(raw, "EDID_Raw_Data");
        CNC_EDID_RESOLVE(length, "EDID_Raw_Data_Length");
        CNC_EDID_RESOLVE(state, "siiTX");
        CNC_EDID_RESOLVE(cec, "EDID_Data");
        CNC_EDID_RESOLVE(get_pa, "SI_CecGetDevicePA");
        CNC_EDID_RESOLVE(set_pa, "SI_CecSetDevicePA");
        CNC_EDID_RESOLVE(allocate, "malloc");
        CNC_EDID_RESOLVE(release, "free");
#undef CNC_EDID_RESOLVE
    }
    const struct cnc_hdmi_edid_io io = {
        .context = &ctx, .read_block = cnc_sdk_edid_read,
        .allocate = cnc_sdk_edid_allocate, .release = cnc_sdk_edid_release,
        .reset_segment = cnc_sdk_edid_reset,
    };
    struct cnc_hdmi_edid result;
    unsigned char *previous = *ctx.raw;
    unsigned short physical = 0xffff;
    int error = cnc_hdmi_edid_acquire(&io, ctx.state->siiTXInputVideoType, &result);
    if (!error) {
        *ctx.raw = result.data; *ctx.length = result.length;
        ctx.state->siiTXOutputVideoType = result.video_type;
        ctx.state->siiTXOutputState = result.hdmi ? 4 : 5;
        ctx.cec[2] = result.hdmi; physical = result.physical;
    } else {
        *ctx.length = 0; *ctx.raw = 0;
        ctx.state->siiTXOutputVideoType = 0;
        ctx.state->siiTXOutputState = error == -2 ? 5 : error == -3 ? 1 : 0;
        ctx.cec[2] = 0;
    }
    ctx.state->siiTXOutputColorDepth = 0;
    *ctx.ddc.error = error ? 1 : 0;
    ctx.cec[0] = physical >> 8; ctx.cec[1] = physical;
    if (ctx.get_pa() != physical) ctx.set_pa(physical);
    ctx.release(previous);
    if (ctx.ddc.scope) dlclose(ctx.ddc.scope);
}

#include "cnc-sdk-dvi-init.h"
void siiTX_DVI_Init(void)
{
    struct cnc_hdmi_dvi_ops io;
    siiTXParameter *state = &siiTX;
    BYTE *auth = &DownStreamAuthState;
    void *scope = 0;
    io.reset=siiTXHardwareReset;io.write_byte=hlWriteByte_8BA;
    io.hdmi_mode=siiTXSetToHDMIMode;io.wake=siiTXWakeUp;
    io.soft_reset=siiTX_SW_Reset;io.de_config=siiTXDEconfig;
    io.video_path=siiTXSetVideoPath;io.tmds_setup=siiTX_TMDS_Setup;
    io.interrupts=siiInitDVIInterruptMasks;io.sleep_us=usleep;
    if (!state || !auth || !io.reset || !io.write_byte || !io.hdmi_mode || !io.wake ||
        !io.soft_reset || !io.de_config || !io.video_path || !io.tmds_setup || !io.interrupts || !io.sleep_us) {
        Dl_info caller;
        if (!dladdr(__builtin_return_address(0),&caller) || !caller.dli_fname) __builtin_trap();
        scope=dlopen(caller.dli_fname,RTLD_LAZY|RTLD_NOLOAD);
        if (!scope) __builtin_trap();
#define CNC_DVI_RESOLVE(member, symbol) do { \
    if (!member) member=dlsym(scope,symbol); \
    if (!member) {dlclose(scope);__builtin_trap();} \
} while (0)
        CNC_DVI_RESOLVE(state,"siiTX");CNC_DVI_RESOLVE(auth,"DownStreamAuthState");
        CNC_DVI_RESOLVE(io.reset,"siiTXHardwareReset");CNC_DVI_RESOLVE(io.write_byte,"hlWriteByte_8BA");
        CNC_DVI_RESOLVE(io.hdmi_mode,"siiTXSetToHDMIMode");CNC_DVI_RESOLVE(io.wake,"siiTXWakeUp");
        CNC_DVI_RESOLVE(io.soft_reset,"siiTX_SW_Reset");CNC_DVI_RESOLVE(io.de_config,"siiTXDEconfig");
        CNC_DVI_RESOLVE(io.video_path,"siiTXSetVideoPath");CNC_DVI_RESOLVE(io.tmds_setup,"siiTX_TMDS_Setup");
        CNC_DVI_RESOLVE(io.interrupts,"siiInitDVIInterruptMasks");CNC_DVI_RESOLVE(io.sleep_us,"usleep");
#undef CNC_DVI_RESOLVE
    }
    cnc_sdk_dvi_init(state,auth,&io);
    if (scope) dlclose(scope);
}

void siiTXTaskHandler(void)
{
    /* NOLOAD finds the already loaded SDK even in a local dlopen scope.
     * Lookup on that handle selects its original instruction body, avoiding
     * recursion through this export. Keep the reference until both calls
     * finish; do not cache addresses across SDK unload/reload cycles.
     */
    void *scope = dlopen("libcstvout.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!scope) __builtin_trap();
    void (*unplug)(void) = dlsym(scope, "siiTXHotPlugInOrOutHandler");
    void (*tick)(void) = dlsym(scope, "siiTXTaskHandler");
    if (!unplug || !tick || tick == siiTXTaskHandler) {
        dlclose(scope);
        __builtin_trap();
    }
    unplug();
    tick();
    dlclose(scope);
}
