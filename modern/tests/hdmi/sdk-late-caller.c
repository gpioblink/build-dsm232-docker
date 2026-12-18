/* A normal late-loaded SDK client: the PLT call must use the same SDK state
 * as this object's local dependency, including RTLD_LOCAL load scopes.
 */
extern unsigned char siiTX[16];
extern unsigned int PictureAspectRatio;
extern void ChangeInitVideoMode(unsigned int);
static unsigned int load_cookie;
unsigned int late_initial_state(unsigned char result[16])
{
    for (unsigned int i = 0; i < 16; i++) result[i] = siiTX[i];
    return ++load_cookie;
}
void late_mode(unsigned int mode, unsigned char result[16])
{
    for (unsigned int i = 0; i < 16; i++) siiTX[i] = 0xa5;
    ChangeInitVideoMode(mode);
    for (unsigned int i = 0; i < 16; i++) result[i] = siiTX[i];
}
void late_boot_mode(unsigned int mode, unsigned int first, unsigned char result[20])
{
    for (unsigned int i = 0; i < 16; i++) siiTX[i] = 0xa5;
    siiTX[15] = first;
    PictureAspectRatio = 0xa5a5a5a5;
    ChangeInitVideoMode(mode);
    for (unsigned int i = 0; i < 16; i++) result[i] = siiTX[i];
    for (unsigned int i = 0; i < 4; i++) result[16+i] = PictureAspectRatio >> (i*8);
}
