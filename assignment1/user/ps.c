#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
    if(argc == 1){
        // if there is no argument,
        return ps(0);
    }
}