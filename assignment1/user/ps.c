#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{   
    printf("pid,state,name");
    printf("\n");
    // question section에서 본대로, argument 형식은 문제가 없다고 가정.
    if(argc == 1){
        // if there is no argument,
        ps(0);
    }
    else{
        for(int i =1; i < argc; i++){
            ps(atoi(argv[i]));
        }
    }
    exit(0);
}