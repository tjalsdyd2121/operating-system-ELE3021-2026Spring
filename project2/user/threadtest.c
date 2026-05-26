
#include "kernel/types.h"
#include "user/user.h"
#include "kernel/riscv.h"
#include "user/uthread.h"

int shared_value = 0;
volatile int thread_exec_failed = 0;

//DO NOTHING.
void
dummy(void *arg) {
  exit(0);
}

//TEST FOR SHARED MEMORY BETWEEN THREADS.
void
th_add(void *arg){
  int n = (int)(uint64)arg;
  shared_value += n;
  exit(0);
}

//TEST FOR KILLING GROUP LEADER.
// DO NOTHING. JUST WAIT UNTIL KILLED BY GROUP LEADER.
void
th_nothing(void *arg){
  while(1);
}

//TEST FOR EXITING GROUP LEADER.
// pause and exit.
void
th_exit(void *arg){
  pause(100);
  exit(0);
}

void
th_exec(void *arg){
  char *args[] = { "echo", "[FAIL] THREAD EXEC EXECUTED.", 0 };
  exec("echo", args);
  thread_exec_failed = 1; // if exec fails, this line will be executed.
  exit(0);
}

void
th_concurrent_sbrk(void *arg){
  // each thread expands and shrinks the heap 100 times.
  for(int i = 0; i < 100; i++){
    void *mem = sbrk(PGSIZE);
    if(mem == (void *)-1){
      printf("[FAIL] CONCURRENT SBRK ALLOCATION FAILED.\n");
      exit(1);
    }
    
  
    char *ptr = (char *)mem;
    ptr[0] = 'X'; 
    ptr[4095] = 'Y';

    // shrink the heap back.
    sbrk(-PGSIZE);
  }
  exit(0);
}

void
test1(){
  printf("\n=== TEST 1. THREAD CREATION/JOIN TEST === \n");
  int created = thread_create(dummy, (void *)0, 1);
  int joined = thread_join();

  printf("THREAD CREATED PID : %d\n", created);
  printf("THREAD JOINED PID : %d\n", joined);

  if(created == joined && created != -1){
    printf("TEST 1 PASS\n");
  }else{
    printf("TEST 1 FAILED\n");
  }
}

void
test2(){
  printf("\n=== TEST 2. MAXIMUM THREAD TEST === \n");
  for(int i = 0; i < 7; i++){
    thread_create(dummy, (void *)0, 1);
  }

  int fail_tid = thread_create(dummy, (void *)0, 1); //MUST BE FAILED.
  if(fail_tid >= 0){
    printf("TEST 2 FAILED.\n");
  }else{
    printf("TEST 2 PASS \n");
  }

  for(int i = 0; i < 7; i++){
    thread_join();
  }
}

void
test3(){
  printf("\n=== TEST 3. SHARED MEMORY TEST === \n");
  shared_value = 0;
  for(int i = 0; i < 5; i++){
    int tid = thread_create(th_add, (void *)10, 1);
    if(tid < 0){
      printf("THREAD CREATION FAILED AT ITERATION %d\n", i);
    }
  }

  for(int i = 0; i < 5; i++){
    thread_join();
  }

  if(shared_value != 50){
    printf("TEST 3 FAILED. EXPECTED VALUE : 50, ACTUAL VALUE : %d\n", shared_value);
    exit(1);
  }else{
    printf("TEST 3 PASS. SHARED VALUE : %d\n", shared_value);
  }
  
}

void
test4(){
  printf("\n=== TEST 4. THREAD CREATION STRESS TEST === \n");
  printf("CREATING THREADS...\n");
  unsigned char failed = 0;
  for(int i = 1; i < 1001; i++){
    int tid = thread_create(dummy, (void *)0, 1);
    if(tid < 0){
      failed = 1;
      break;
    }
    thread_join();
    if(i % 100 == 0){
      printf("%d THREADS CREATED AND JOINED\n", i);
    }
  }

  if(!failed){
    printf("TEST 4 PASS.\n");
  }else{
    printf("TEST 4 FAILED.\n");
  }
}

void
test5(){
  printf("\n=== TEST 5. GROUP LEADER EXIT TEST === \n");
  int pid = fork();
  if(pid < 0){
    printf("FORK FAILED\n");
    exit(1);
  }else if(pid == 0){
    for(int i = 0; i < 7; i++) thread_create(th_nothing, (void *)0, 1);
    exit(0);
  }else{
    wait(0);
    
    int create_count = 0;
    for(int i = 0; i < 70; i++){
      int child_pid = fork();
      if(child_pid < 0){
        break;
      }else if(child_pid == 0){
        exit(0);
      }else{
        create_count++;
      }
    }

    for(int i = 0; i < create_count; i++){
      wait(0);
    }

    if(create_count < 60) printf("TEST 5 FAILED\n");
    else printf("TEST 5 PASS\n");
  }
}

void
test6(){
  printf("\n=== TEST 6. THREAD GROUP EXEC TEST === \n");
  int pid = fork();
  if(pid < 0){
    printf("FORK FAILED\n");
    exit(1);
  }else if(pid == 0){
    for(int i = 0; i < 6; i++) thread_create(th_nothing, (void *)0, 1);
    thread_create(th_exec, (void *)0, 1); //must be failed.
    pause(20);
    if(thread_exec_failed){
      printf("[PASS] THREAD EXEC FAILED AS EXPECTED\n");
    }
    exec("echo", (char *[]){ "echo", "[PASS] LEADER EXEC PASSED.", 0});
    printf("[FAIL] LEADER EXEC FAILED.\n");
    exit(1);
  }else{
    wait(0);
    
    int create_count = 0;
    for(int i = 0; i < 70; i++){
      int child_pid = fork();
      if(child_pid < 0){
        break;
      }else if(child_pid == 0){
        exit(0);
      }else{
        create_count++;
      }
    }

    for(int i = 0; i < create_count; i++){
      wait(0);
    }

    if(create_count < 60) printf("[FAIL] EXEC RESOURCE MANAGEMENT\n");
    else printf("[PASS] EXEC RESOURCE MANAGEMENT\n");
  }
}

void
test7(){
  printf("\n=== TEST 7. KILL TEST === \n");
  int pid = fork();
  if(pid < 0){
    printf("FORK FAILED\n");
    exit(1);
  }else if(pid == 0){
    for(int i = 0; i < 6; i++) thread_create(th_nothing, (void *)0, 1);
    int tid = thread_create(th_nothing, (void *)0, 1);
    kill(tid); // kill one of the sibling threads.

    printf("[FAIL] KILL TEST FAILED\n"); // this should not be printed.
    exit(1);
  }else{
    wait(0);

    int create_count = 0;
    for(int i = 0; i < 70; i++){
      int child_pid = fork();
      if(child_pid < 0){
        break;
      }else if(child_pid == 0){
        exit(0);
      }else{
        create_count++;
      }
    }

    for(int i = 0; i < create_count; i++){
      wait(0);
    }

    if(create_count > 60) printf("[PASS] KILL TEST PASSED\n");
  }
}

void
test8(){
  printf("\n=== TEST 8. WAIT TEST === \n");
  int tid = -1;
  int pid = fork();
  if(pid < 0){
    printf("FORK FAILED\n");
    exit(1);
  }else if(pid == 0){
    tid = thread_create(th_exit, (void *)0, 1); // create a thread which will exit soon.
    pause(10); // wait until the thread exits.
    exit(0);
  }else{
    int result = wait(0);
    if(result < 0 || result == tid){
      printf("[FAIL] WAIT TEST FAILED\n");
    }else if(result == pid){
      printf("[PASS] SUCCESSFULLY WAITED FOR GROUP LEADER PROCESS\n");
    }else{
      printf("[FAIL] WAIT TEST FAILED. WAIT RETURNED UNKNOWN PID : %d\n", result);
    } 
  }
}

void
test9(){
  printf("\n=== TEST 9. CONCURRENCY STRESS TEST === \n");
  
  int created = 0;

  for(int i = 0; i < 5; i++){
    int tid = thread_create(th_concurrent_sbrk, (void *)0, 1);
    if(tid > 0){
      created++;
    }else{
      printf("THREAD CREATION FAILED AT ITERATION %d\n", i);
    }
  }

  for(int i = 0; i < created; i++){
    thread_join();
  }

  if(created == 5){
    printf("[PASS] CONCURRENCY SBRK TEST PASSED. NO KERNEL PANIC.\n");
  }else{
    printf("[FAIL] FAILED TO CREATE TARGET NUMBER OF THREADS.\n");
  }
}

int
main(void){
  test1();
  test2();
  test3();
  test4();
  test5();
  test6();
  test7();
  test8();
  test9();
  //test_hack_leak();
  //test_sbrk_race();
  // exec("usertests", (char *[]){ "usertests", 0});
  return 0;
}
// // user/watershapetest.c

// #include "kernel/types.h"
// #include "kernel/stat.h"
// #include "user/user.h"
// #include "user/uthread.h"

// #define NTHREAD 8
// #define ROUNDS 10

// volatile int shared_counter = 0;

// void
// basic_worker(void *arg)
// {
//     int *x = (int *)arg;
//     *x = 1234;
//     exit(0);
// }

// void
// counter_worker(void *arg)
// {
//     int loops = *(int *)arg;

//     for(int i = 0; i < loops; i++){
//         shared_counter++;
//     }

//     exit(0);
// }

// void
// stack_worker(void *arg)
// {
//     int local;

//     printf("thread pid=%d local addr=%p\n",
//            getpid(),
//            &local);

//     exit(0);
// }

// void
// pause_worker(void *arg)
// {
//     int ticks = *(int *)arg;

//     pause(ticks);

//     exit(0);
// }

// void
// fd_worker(void *arg)
// {
//     int fd = *(int *)arg;

//     close(fd);

//     exit(0);
// }

// void
// exec_worker(void *arg)
// {
//     char *argv[] = {"echo", "BAD", 0};

//     int ret = exec("echo", argv);

//     printf("exec from non-leader ret=%d\n", ret);

//     exit(0);
// }

// void
// infinite_worker(void *arg)
// {
//     while(1){
//         pause(1);
//     }
// }

// void
// test_basic_create_join()
// {
//     printf("\n=== test_basic_create_join ===\n");

//     int x = 0;

//     if(thread_create(basic_worker, &x, 1) < 0){
//         printf("FAIL: thread_create\n");
//         return;
//     }

//     thread_join();

//     if(x == 1234)
//         printf("PASS\n");
//     else
//         printf("FAIL x=%d\n", x);
// }

// void
// test_shared_memory()
// {
//     printf("\n=== test_shared_memory ===\n");

//     shared_counter = 0;

//     int loops = 10000;

//     for(int i = 0; i < 4; i++){

//         if(thread_create(counter_worker,
//                          &loops,
//                          1) < 0){

//             printf("FAIL create\n");
//             return;
//         }
//     }

//     for(int i = 0; i < 4; i++)
//         thread_join();

//     printf("shared_counter=%d\n",
//            shared_counter);

//     if(shared_counter > 0)
//         printf("PASS\n");
//     else
//         printf("FAIL\n");
// }

// void
// test_pid_difference()
// {
//     printf("\n=== test_pid_difference ===\n");

//     printf("leader pid=%d\n",
//            getpid());

//     if(thread_create(stack_worker,
//                      0,
//                      1) < 0){

//         printf("FAIL create\n");
//         return;
//     }

//     thread_join();

//     printf("PASS\n");
// }

// void
// test_many_threads()
// {
//     printf("\n=== test_many_threads ===\n");

//     int ticks = 10;

//     for(int r = 0; r < ROUNDS; r++){

//         printf("round %d\n", r);

//         for(int i = 0;
//             i < NTHREAD - 1;
//             i++){

//             int ret =
//                 thread_create(pause_worker,
//                               &ticks,
//                               1);

//             if(ret < 0){

//                 printf("FAIL create "
//                        "round=%d idx=%d\n",
//                        r,
//                        i);

//                 return;
//             }
//         }

//         for(int i = 0;
//             i < NTHREAD - 1;
//             i++){

//             thread_join();
//         }
//     }

//     printf("PASS\n");
// }

// void
// test_trapframe_slot_reuse()
// {
//     printf("\n=== "
//            "test_trapframe_slot_reuse "
//            "===\n");

//     int ticks = 1;

//     for(int r = 0; r < 10; r++){

//         for(int i = 0;
//             i < NTHREAD - 1;
//             i++){

//             int ret =
//                 thread_create(pause_worker,
//                               &ticks,
//                               1);

//             if(ret < 0){

//                 printf("FAIL reuse "
//                        "round=%d idx=%d\n",
//                        r,
//                        i);

//                 return;
//             }
//         }

//         for(int i = 0;
//             i < NTHREAD - 1;
//             i++){

//             thread_join();
//         }
//     }

//     printf("PASS\n");
// }

// void
// test_thread_limit()
// {
//     printf("\n=== "
//            "test_thread_limit "
//            "===\n");

//     int ticks = 100;

//     int success = 0;

//     for(int i = 0; i < 32; i++){

//         int ret =
//             thread_create(pause_worker,
//                           &ticks,
//                           1);

//         if(ret >= 0)
//             success++;
//         else{

//             printf("create failed "
//                    "at i=%d\n",
//                    i);

//             break;
//         }
//     }

//     printf("created=%d threads\n",
//            success);

//     for(int i = 0;
//         i < success;
//         i++){

//         thread_join();
//     }

//     printf("PASS\n");
// }

// void
// test_fd_duplication()
// {
//     printf("\n=== "
//            "test_fd_duplication "
//            "===\n");

//     int fd = open("README", 0);

//     if(fd < 0){

//         printf("FAIL open\n");
//         return;
//     }

//     if(thread_create(fd_worker,
//                      &fd,
//                      1) < 0){

//         printf("FAIL create\n");
//         close(fd);
//         return;
//     }

//     thread_join();

//     char buf[4];

//     int n = read(fd,
//                  buf,
//                  sizeof(buf));

//     if(n >= 0)
//         printf("PASS parent fd usable\n");
//     else
//         printf("FAIL parent fd broken\n");

//     close(fd);
// }

// void
// test_exec_nonleader_fail()
// {
//     printf("\n=== "
//            "test_exec_nonleader_fail "
//            "===\n");

//     if(thread_create(exec_worker,
//                      0,
//                      1) < 0){

//         printf("FAIL create\n");
//         return;
//     }

//     thread_join();

//     printf("PASS\n");
// }

// void
// test_kill_group()
// {
//     printf("\n=== "
//            "test_kill_group "
//            "===\n");

//     int pid = fork();

//     if(pid < 0){

//         printf("FAIL fork\n");
//         return;
//     }

//     if(pid == 0){

//         for(int i = 0; i < 4; i++){

//             thread_create(infinite_worker,
//                           0,
//                           1);
//         }

//         pause(1000);

//         exit(0);
//     }

//     pause(50);

//     kill(pid);

//     wait(0);

//     printf("PASS\n");
// }



// int
// main(int argc, char *argv[])
// {
//     test_basic_create_join();

//     test_shared_memory();

//     test_pid_difference();

//     test_many_threads();

//     test_trapframe_slot_reuse();

//     test_thread_limit();

//     test_fd_duplication();

//     test_exec_nonleader_fail();

//     test_kill_group();


//     printf("\nALL TESTS DONE\n");

//     exit(0);
// }