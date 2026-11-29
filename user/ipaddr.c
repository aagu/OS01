#include <unistd.h>
#include <stdlib.h>
#include <sys/syscall.h>

int main(void)
{
    /* get netif IPv4 address via SYS_getifaddr */
    int64_t ip = syscall(SYS_getifaddr, 0, 0, 0);
    if (ip <= 0) {
        write(2, "no IP\n", 6);
        exit(1);
    }

    /* The returned word is the raw ip4_addr_t.addr field: its bytes in
     * memory are the address in network byte order (the same convention as
     * struct in_addr.s_addr), so byte 0 is the first octet. */
    unsigned char *b = (unsigned char *)&ip;
    char out[20];
    int p = 0;
    for (int i = 0; i < 4; i++) {
        unsigned int o = (unsigned int)b[i];
        if (o >= 100) out[p++] = 48 + o / 100;
        if (o >= 10)  out[p++] = 48 + (o / 10) % 10;
        out[p++] = 48 + o % 10;
        if (i < 3) out[p++] = 46;
    }
    out[p++] = 10;
    write(1, out, p);
    exit(0);
}
