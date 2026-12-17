#include "../sc_voice.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Compare the streamed blocks to a seekable reference decode, including
   the final sample and interpolation at each block boundary. */
int main(int argc, char **argv)
{
    assert(argc > 1);
    for (int i = 1; i < argc; ++i) {
        SCVoiceReader reader;
        OggVorbis_File vf;
        assert(!sc_voice_open(&reader, argv[i]));
        assert(!ov_fopen(argv[i], &vf));
        int frames = (int)ov_pcm_total(&vf, -1), n = 0, link;
        assert(frames > 0);
        short *ref = malloc((frames + 1) * sizeof(short));
        assert(ref);
        while (n < frames) {
            long bytes = ov_read(&vf, (char *)(ref+n), (frames-n)*2, 0, 2, 1, &link);
            assert(bytes > 0);
            n += bytes/2;
        }
        ref[n] = ref[n-1];
        ov_clear(&vf);
        int pos = 0;
        do {
            short block[2049];
            int len = sc_voice_read(&reader, block, 2048);
            if (!len || pos + len > n*reader.factor) {
                fprintf(stderr, "%s: unexpected length at %d, block=%d expected=%d\n",
                        argv[i], pos, len, n*reader.factor);
                return 1;
            }
            for (int k = 0; k < len; ++k, ++pos) {
                int j = pos / reader.factor;
                int want = ref[j];
                if (pos % reader.factor) want += (ref[j+1] - ref[j]) >> 1;
                assert(block[k] == want);
            }
        } while (reader.have);
        assert(pos == n*reader.factor);
        free(ref);
        ov_clear(&reader.file);
    }
    printf("PASS: %d streamed clips match full PCM decode\n", argc-1);
}
