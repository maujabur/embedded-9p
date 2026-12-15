#include <stdio.h>
#include "synth.h"

int main(void)
{
    static e9p_session session;
    static e9p_fid fids[64];
    static synth provider;
    e9p_config cfg = {4096, 64, 0};
    unsigned char in[4096], out[4096];
    size_t n;
    synth_init(&provider);
    if (e9p_session_init(&session, fids, 64, &cfg, &synth_provider, &provider) != E9P_OK)
        return 1;
    while (fread(in, 1, 4, stdin) == 4) {
        size_t len = in[0] + 256u * in[1];
        if (in[2] || in[3] || len < 7 || len > sizeof in ||
            fread(in + 4, 1, len - 4, stdin) != len - 4)
            return 2;
        if (e9p_session_handle(&session, in, len, out, sizeof out, &n) != E9P_DONE)
            return 3;
        if (fwrite(out, 1, n, stdout) != n || fflush(stdout))
            return 4;
    }
    return ferror(stdin);
}
