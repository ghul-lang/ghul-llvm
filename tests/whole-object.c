/*
 * The C program tests/smoke.sh links with the object --emit=whole-obj makes of
 * whole-object.ll. It calls in from the main thread, and from eight threads at
 * once, three times over. Exits with 0 if every call was right.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

int64_t churn(int64_t count);
int32_t catches(void);
int32_t reads(const int32_t *from);

#ifdef __cplusplus
}
#endif

static void *work(void *unused) {
    (void)unused;

    int32_t number = 42;
    intptr_t wrong = 0;

    for (int i = 0; i < 500; i++) {
        wrong += churn(1000) != 499500;
        wrong += catches() != 5;
        wrong += reads(&number) != 42;
        wrong += reads(NULL) != 7;
    }

    return (void *)wrong;
}

int main(void) {
    intptr_t wrong = (intptr_t)work(NULL);

    for (int round = 0; round < 3; round++) {
        pthread_t threads[8];

        for (int i = 0; i < 8; i++) {
            if (pthread_create(&threads[i], NULL, work, NULL) != 0) {
                return 2;
            }
        }

        for (int i = 0; i < 8; i++) {
            void *result;
            pthread_join(threads[i], &result);
            wrong += (intptr_t)result;
        }
    }

    printf("%ld wrong\n", (long)wrong);
    return wrong != 0;
}
