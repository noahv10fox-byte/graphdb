#define _GNU_SOURCE
#include "graphdb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define MAXNODES 100000
#define MAXEDGES 100000

typedef struct { long id; char label[64]; char props[256]; } node_t;
typedef struct { long id; long src,dst; char type[64]; char props[256]; } edge_t;

typedef struct {
    char dir[1024];
    node_t *nodes; size_t nnode, cnode;
    edge_t *edges; size_t nedge, cedge;
    long nextNodeId, nextEdgeId;
    /* B-tree index: node id -> array index (parallel) */
} db_t;

static void ensure_dir(const char *d){ mkdir(d,0777); }

static char *path_join(char *buf,size_t cap,const char *a,const char *b){
    snprintf(buf,cap,"%s/%s",a,b); return buf;
}

static db_t *db_open(const char *dir){
    db_t *db=calloc(1,sizeof(*db));
    strncpy(db->dir,dir,sizeof db->dir-1);
    ensure_dir(dir);
    db->nodes=calloc(1024,sizeof(node_t)); db->cnode=1024;
    db->edges=calloc(1024,sizeof(edge_t)); db->cedge=1024;
    /* load nodes */
    char p[2048];
    snprintf(p,sizeof p,"%s/nodes.tsv",dir);
    FILE *f=fopen(p,"r");
    if(f){
        char line[1024];
        while(fgets(line,sizeof line,f)){
            node_t n; memset(&n,0,sizeof n);
            /* id\tlabel\tprops */
            char *t=strtok(line,"\t\n");
            if(!t) continue;
            n.id=atol(t);
            t=strtok(NULL,"\t\n"); if(t) strncpy(n.label,t,sizeof n.label-1);
            t=strtok(NULL,"\t\n"); if(t) strncpy(n.props,t,sizeof n.props-1);
            if(db->nnode==db->cnode){ db->cnode*=2; db->nodes=realloc(db->nodes,db->cnode*sizeof(node_t));}
            db->nodes[db->nnode++]=n;
            if(n.id>=db->nextNodeId) db->nextNodeId=n.id+1;
        }
        fclose(f);
    }
    snprintf(p,sizeof p,"%s/edges.tsv",dir);
    f=fopen(p,"r");
    if(f){
        char line[1024];
        while(fgets(line,sizeof line,f)){
            edge_t e; memset(&e,0,sizeof e);
            char *t=strtok(line,"\t\n");
            if(!t) continue;
            e.id=atol(t);
            t=strtok(NULL,"\t\n"); if(t) e.src=atol(t);
            t=strtok(NULL,"\t\n"); if(t) e.dst=atol(t);
            t=strtok(NULL,"\t\n"); if(t) strncpy(e.type,t,sizeof e.type-1);
            t=strtok(NULL,"\t\n"); if(t) strncpy(e.props,t,sizeof e.props-1);
            if(db->nedge==db->cedge){ db->cedge*=2; db->edges=realloc(db->edges,db->cedge*sizeof(edge_t));}
            db->edges[db->nedge++]=e;
            if(e.id>=db->nextEdgeId) db->nextEdgeId=e.id+1;
        }
        fclose(f);
    }
    if(db->nextNodeId==0) db->nextNodeId=1;
    if(db->nextEdgeId==0) db->nextEdgeId=1;
    return db;
}

static void db_save(db_t *db){
    char p[2048];
    snprintf(p,sizeof p,"%s/nodes.tsv",db->dir);
    FILE *f=fopen(p,"w");
    for(size_t i=0;i<db->nnode;i++){
        fprintf(f,"%ld\t%s\t%s\n",db->nodes[i].id,db->nodes[i].label,db->nodes[i].props);
    }
    fclose(f);
    snprintf(p,sizeof p,"%s/edges.tsv",db->dir);
