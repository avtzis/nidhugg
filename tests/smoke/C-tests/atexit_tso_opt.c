// nidhuggc: -std=c11 -- --keep-going --tso --optimal
// Store buffering between main (x = 1; y in an atexit handler) and a thread.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

atomic_int x, y;
atomic_int a = 1; // what the handler read from y

static void handler(void) {
  int r = atomic_load_explicit(&y, memory_order_relaxed);
  atomic_store(&a, r);
}

static void *thread(void *arg) {
  atomic_store(&y, 1);
  int b = atomic_load(&x);
  assert(atomic_load(&a) || b); // can fail under TSO
  return NULL;
}

int main(void) {
  pthread_t t;
  atexit(handler);
  pthread_create(&t, NULL, thread, NULL);
  atomic_store_explicit(&x, 1, memory_order_relaxed);
  return 0; // x = 1 may still be buffered when handler() runs
}
