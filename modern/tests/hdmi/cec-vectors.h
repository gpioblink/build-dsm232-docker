/* Explicit CTA/CEC inputs and expected publication, independent of parser code. */
#define CNC_CEC_VECTOR_COUNT 16
struct cec_vector {
    unsigned char data[128], result, sink, high, low;
    unsigned short initial, physical;
    unsigned int writes;
};
static void cec_vector(unsigned int id, struct cec_vector *v)
{
    unsigned int i;
    static const unsigned char hdmi[] = {0x65, 3, 12, 0, 0x12, 0x30};
    static const unsigned char other[] = {0x65, 0xaa, 0xbb, 0xcc, 0xfe, 0xdc};
    for (i = 0; i < sizeof(*v); i++) ((unsigned char *)v)[i] = 0;
    v->data[0] = 2; v->data[1] = 3;
    v->high = v->low = 0xa5;
    v->initial = v->physical = 0x2000;
    if (id == 0) return; /* empty CTA block */
    if (id == 1 || id == 2 || id == 3 || id == 4 || id == 5 ||
        id == 6 || id == 11 || id == 12 || id == 15) {
        v->data[2] = 10;
        for (i = 0; i < 6; i++) v->data[4+i] = hdmi[i];
        v->sink = 1; v->high = 0x12; v->low = 0x30;
        v->physical = 0x1230; v->writes = 1;
    }
    switch (id) {
    case 1: break;
    case 2: /* an unrelated vendor before HDMI must not program its bytes */
        v->data[2] = 16;
        for (i = 0; i < 6; i++) {v->data[4+i] = other[i];v->data[10+i] = hdmi[i];}
        break;
    case 3: /* later non-HDMI VSDB must not overwrite the HDMI address */
        v->data[2] = 16;
        for (i = 0; i < 6; i++) v->data[10+i] = other[i];
        break;
    case 4: /* optional VSDB payload is not a second block header */
        v->data[2] = 13;v->data[4] = 0x68;
        v->data[10] = 0x65;v->data[11] = 0x21;v->data[12] = 0x43;
        break;
    case 5: /* video payload bytes can resemble a vendor header */
        v->data[2] = 14;v->data[4] = 0x43;
        v->data[5] = 0x65;v->data[6] = 3;v->data[7] = 12;
        for (i = 0; i < 6; i++) v->data[8+i] = hdmi[i];
        break;
    case 6: v->initial = 0x1230;v->writes = 0;break;
    case 7: /* an HDMI OUI without PA bytes cannot consume the next block */
        v->data[2] = 10;v->data[4] = 0x63;
        v->data[5] = 3;v->data[6] = 12;v->data[7] = 0;
        v->data[8] = 0x41;v->data[9] = 0x10;
        break;
    case 8: v->data[2] = 3;v->result = 255;v->sink = 0xa5;break;
    case 9: v->data[2] = 128;v->result = 255;v->sink = 0xa5;break;
    case 10:v->data[2] = 255;v->result = 255;v->sink = 0xa5;break;
    case 11: /* reject the entire collection before publishing an early PA */
        v->data[2] = 11;v->data[10] = 0x43;
        v->result = 255;v->sink = v->high = v->low = 0xa5;
        v->physical = v->initial;v->writes = 0;break;
    case 12: /* the last payload byte is 126; byte 127 is checksum */
        for (i = 0; i < 128; i++) v->data[i] = 0;
        v->data[0] = 2;v->data[1] = 3;v->data[2] = 127;
        for (i = 0; i < 6; i++) v->data[121+i] = hdmi[i];
        break;
    case 13: /* a complete unrelated vendor block does not own CEC */
        v->data[2] = 10;
        for (i = 0; i < 6; i++) v->data[4+i] = other[i];
        break;
    case 14:v->data[0] = 1;v->result = 255;v->sink = 0xa5;break;
    case 15: /* all 31 payload bytes must be skipped as one block */
        v->data[2] = 36;v->data[4] = 0x7f;
        for (i = 10; i < 36; i++) v->data[i] = 0x65;
        break;
    }
}
