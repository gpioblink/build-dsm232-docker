/* A normal SDK client, used both at initial load and through late dlopen. */
#include "cec-vectors.h"
extern unsigned char EDID_Data[3];
extern unsigned char Parse861CEC(unsigned char *);
unsigned short cec_physical;
unsigned int cec_writes;
unsigned short SI_CecGetDevicePA(void) {return cec_physical;}
void SI_CecSetDevicePA(unsigned short value) {cec_physical = value;cec_writes++;}
extern unsigned char *cec_guarded_buffer(void);
unsigned int sdk_cec_case(unsigned int id, unsigned int record[7])
{
    struct cec_vector v;
    unsigned char *data = cec_guarded_buffer();
    cec_vector(id, &v);
    for (unsigned int i = 0; i < 128; i++) data[i] = v.data[i];
    for (unsigned int i = 0; i < 3; i++) EDID_Data[i] = 0xa5;
    cec_physical = v.initial;cec_writes = 0;
    record[0] = id;record[1] = Parse861CEC(data);
    record[2] = EDID_Data[2];record[3] = EDID_Data[0];record[4] = EDID_Data[1];
    record[5] = cec_physical;record[6] = cec_writes;
    for (unsigned int i = 0; i < 128; i++) if (data[i] != v.data[i]) return 1;
    return 0;
}
