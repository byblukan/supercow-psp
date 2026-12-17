#ifndef SC_IMA_H
#define SC_IMA_H

/* Mono Microsoft IMA WAV blocks from tools/build_sounds.py. Each block
   starts with its own predictor, so playback needs no seeking or I/O. */
#define SC_IMA_BYTES 1024
#define SC_IMA_FRAMES (1 + 2 * (SC_IMA_BYTES - 4))

static void sc_ima_decode(const unsigned char *src, short *out)
{
    static const short steps[89] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,
        66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,
        371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,
        1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,
        5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,
        16818,18500,20350,22385,24623,27086,29794,32767
    };
    static const signed char adjust[] = {-1,-1,-1,-1,2,4,6,8};
    int value = (short)(src[0] | (src[1] << 8));
    int index = src[2] > 88 ? 88 : src[2];
    *out++ = value;
    for (int i = 4; i < SC_IMA_BYTES; i++) {
        int byte = src[i];
        for (int shift = 0; shift <= 4; shift += 4) {
            int code = byte >> shift;
            int magnitude = code & 7;
            int delta = ((2 * magnitude + 1) * steps[index]) >> 3;
            value += (code & 8) ? -delta : delta;
            if (value > 32767) value = 32767;
            if (value < -32768) value = -32768;
            index += adjust[magnitude];
            if (index < 0) index = 0;
            if (index > 88) index = 88;
            *out++ = (short)value;
        }
    }
}
#endif
