// nidhuggc: -std=c11 -- --pso --source
#include <pthread.h>
#include <stdatomic.h>

#define STORE(v, n) atomic_store_explicit(&(v), n, memory_order_relaxed)

atomic_int x, y;

static void *t(void *arg) {
  STORE(x, 1);
  STORE(y, 2);
  return NULL;
}

int main(void) {
  pthread_t p;
  pthread_create(&p, NULL, t, NULL);
  STORE(x, 3);
  STORE(y, 4);
  return 0;
}
