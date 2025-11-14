#include <stdio.h>
#include <pthread.h>

void* worker(void* arg) {
  puts("hello from thread");
  return NULL;
}

int main() {
  pthread_t t,y,u,i,o;
  pthread_create(&t, NULL, worker, NULL);
  pthread_create(&y, NULL, worker, NULL);
  pthread_create(&u, NULL, worker, NULL);
  pthread_create(&i, NULL, worker, NULL);
  pthread_create(&o, NULL, worker, NULL);
  
  pthread_join(t, NULL);
  pthread_join(y, NULL);
  pthread_join(u, NULL);
  pthread_join(i, NULL);
  pthread_join(o, NULL);
  
  puts("done");
  return 0;
}
