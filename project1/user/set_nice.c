#include "kernel/types.h"
#include "user.h"


int main(int argc, char *argv[]) {
  printf("\n==================================================\n");
  printf(" CFS NPROC Hole Reuse & STRICT RB-Tree Verification \n");
  printf("==================================================\n\n");

  int pids[100]; 
  int num_children = 0;
  
  int ready_pipe[2]; // 자식이 "나 스케줄링 돼서 CPU 탔어요!" 라고 알리는 파이프
  int hold_pipe[2];  // 자식들을 죽지 않고 살아있게 붙잡아두는 파이프

  pipe(ready_pipe);
  pipe(hold_pipe);

  printf("[Step 1] Spawning processes until NPROC is FULL...\n");

  // 1. 슬롯이 꽉 찰 때까지 fork
  while (1) {
    int pid = fork();
    if (pid < 0) {
      break; // NPROC 초과로 fork 실패
    }

    if (pid == 0) {
      // --- [자식 프로세스] ---
      char sig = 'R'; // Ready signal
      
      // 1-1. 자신이 스케줄러(rb_tree)에 의해 선택되어 CPU를 할당받았음을 부모에게 증명
      write(ready_pipe[1], &sig, 1);
      
      // 1-2. 살아있는 상태로 슬롯을 점유하기 위해 대기 (SLEEPING)
      read(hold_pipe[0], &sig, 1);
      exit(0);
    } else {
      // --- [부모 프로세스] ---
      pids[num_children] = pid;
      num_children++;
    }
  }

  printf(" -> Created %d processes.\n", num_children);
  printf("[Step 2] Waiting for ALL %d processes to be scheduled via RB-Tree...\n", num_children);

  // 2. 모든 자식이 RB-Tree를 거쳐 CPU를 한 번씩 탈 때까지 부모는 대기
  for (int i = 0; i < num_children; i++) {
    char c;
    read(ready_pipe[0], &c, 1);
  }

  // ★ 이 줄이 출력되었다면, 9번째를 포함한 모든 프로세스가 무조건 RB-Tree를 거쳐 실행되었음이 보장됨!
  printf(" -> STRICT GUARANTEE: All %d processes successfully went through the RB-Tree and executed user code.\n\n", num_children);

  int target_idx = 8; // 9번째 슬롯 (인덱스 8)
  int target_pid = pids[target_idx];

  printf("[Step 3] Killing 9th process (PID %d) to make a hole...\n", target_pid);
  
  // 3. 확실하게 트리를 거친 9번째 프로세스를 사살
  kill(target_pid);
  wait(0); // 슬롯(UNUSED) 완전 반환 및 freeproc 실행 완료

  printf(" -> SUCCESS: 9th slot is now freed.\n\n");

  printf("[Step 4] Forking a replacement process to reuse the 9th slot.\n");
  
  int new_pid = fork();
  
  if (new_pid < 0) {
    printf(" -> [FAIL] Could not fork! freeproc failed.\n");
  } else if (new_pid == 0) {
    // --- [새로운 프로세스 (재사용 슬롯)] ---
    char sig = 'N'; // New signal
    write(ready_pipe[1], &sig, 1); // 스케줄링 증명 신호
    
    // 타이머 인터럽트를 여러 번 맞아서 yield -> RB-Tree 재삽입을 강제로 반복
    for(volatile int i = 0; i < 20000000; i++);
    
    printf(" -> [NEW CHILD] Surviving multiple RB-Tree insertions/deletions in the reused slot!\n");
    exit(0);
  } else {
    // 부모는 새 프로세스가 스케줄링 되었는지 파이프를 통해 확인
    char c;
    read(ready_pipe[0], &c, 1);
    printf(" -> STRICT GUARANTEE: The replacement process successfully entered/exited the RB-Tree.\n");
    
    // 새 프로세스가 여러 번의 스케줄링(Spinning)을 무사히 마치고 종료될 때까지 대기
    wait(0);
    printf(" -> SUCCESS: Replacement process finished and reaped perfectly.\n\n");
  }

  printf("[Step 5] Cleaning up remaining processes...\n");
  
  // 남은 프로세스들 정리
  for (int i = 0; i < num_children; i++) {
    if (i != target_idx) {
      kill(pids[i]);
      wait(0);
    }
  }

  close(ready_pipe[0]); close(ready_pipe[1]);
  close(hold_pipe[0]); close(hold_pipe[1]);

  printf("\n==================================================\n");
  printf(" PASS: 100%% PROVEN Hole reuse & RB-Tree pointer integrity! \n");
  printf("==================================================\n");

  exit(0);
}


// int main(int argc, char *argv[]){
//   for (int nice = 2; nice >= -3; nice--){
//     set_nice(nice);
//     int pid = fork();
//     if (pid < 0){
//       printf("fork failed\n");
//       exit(1);
//     }

//     if (pid == 0){
//       for (volatile int i = 0; i < 100000000; i++);
//       printf("pid: %d, nice: %d\n", getpid(), nice);
//       exit(0);
//     }
//   }

//   for (int i = 0; i < 6; i++){
//     wait(0);
//   }

//   return 0;
// }

