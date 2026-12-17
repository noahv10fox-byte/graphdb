#include "graphdb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc,char **argv){
    if(argc<3){ fprintf(stderr,"usage: graphdb <dir> query <query>\n  graphdb <dir> dump\n"); return 2;}
    if(strcmp(argv[2],"dump")==0) return graphdb_dump(argv[1]);
    if(strcmp(argv[2],"query")==0){
        /* join rest */
        char q[4096]; q[0]=0;
        for(int i=3;i<argc;i++){ if(q[0]) strcat(q," "); strcat(q,argv[i]); }
        return graphdb_run_query(argv[1],q);
    }
    fprintf(stderr,"unknown command\n");
    return 2;
}
