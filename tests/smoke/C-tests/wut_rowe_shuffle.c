// nidhuggc: -std=c11 -- --keep-going --tso --optimal
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#define LOAD(v) atomic_load_explicit(&(v), memory_order_relaxed)
#define STORE(v, n) atomic_store_explicit(&(v), n, memory_order_relaxed)

atomic_int x, z;

static void *t1(void *arg) {
  STORE(z, 1);
  return NULL;
}

static void *t2(void *arg) {
  STORE(x, 2);
  int a = LOAD(x);
  int b = LOAD(x);
  return (void *)(intptr_t)(10 * a + b);
}

static void *t3(void *arg) {
  int c = LOAD(x);
  STORE(x, 3);
  return (void *)(intptr_t)c;
}

int main(void) {
  pthread_t p1, p2, p3;
  void *ab, *c;
  pthread_create(&p1, NULL, t1, NULL);
  pthread_create(&p2, NULL, t2, NULL);
  pthread_create(&p3, NULL, t3, NULL);
  STORE(x, 1);
  int d = LOAD(z);
  int e = LOAD(x);
  int f = LOAD(x);
  pthread_join(p2, &ab);
  pthread_join(p3, &c);
  assert(!((intptr_t)ab == 33 && (intptr_t)c == 0 && d == 1 && e == 1 && f == 2));
  return 0;
}
