// nidhuggc: -std=c11 -- --tso --source
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>

atomic_int y;

static void *t(void *arg) {
  atomic_store(&y, 9);
  return NULL;
}

int main(void) {
  pthread_t p;
  pthread_create(&p, NULL, t, NULL);
  atomic_store_explicit(&y, 1, memory_order_relaxed);
  pthread_join(p, NULL);
  assert(atomic_load(&y) != 1); // can fail
  return 0;
}
