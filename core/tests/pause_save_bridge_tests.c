#include <vise/core_runtime.h>

#include <stdio.h>

int main(void)
{
    const uint64_t sentinel = UINT64_C(0x123456789abcdef0);
    for (int32_t action = -1; action <= 5; ++action) {
        uint64_t out = sentinel;
        if (vise_core_pause_save(action, NULL) != 0 ||
            vise_core_pause_save(action, &out) != 0 || out != sentinel) {
            fprintf(stderr, "pause save bridge did not fail closed for action %d\n", (int)action);
            return 1;
        }
    }
    return 0;
}
