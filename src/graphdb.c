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
    f=fopen(p,"w");
    for(size_t i=0;i<db->nedge;i++){
        fprintf(f,"%ld\t%ld\t%ld\t%s\t%s\n",db->edges[i].id,db->edges[i].src,db->edges[i].dst,db->edges[i].type,db->edges[i].props);
    }
    fclose(f);
}

/* B-tree index (in-memory) for node id -> index */
typedef struct btnode btnode_t;
struct btnode {
    int leaf;
    size_t n;
    long keys[64];
    long vals[64];
    btnode_t *child[65];
};
typedef struct { btnode_t *root; } btree_t;

static btree_t *bt_new(void){ btree_t *t=calloc(1,sizeof(*t)); return t; }
static void bt_split(btnode_t *parent, int i, btnode_t *y){
    btnode_t *z=calloc(1,sizeof(*z));
    z->leaf=y->leaf;
    z->n=31; /* order 64, split half */
    for(int j=0;j<31;j++){ z->keys[j]=y->keys[j+32]; z->vals[j]=y->vals[j+32]; }
    if(!y->leaf) for(int j=0;j<32;j++) z->child[j]=y->child[j+32];
    y->n=31;
    for(int j=parent->n;j>=i+1;j--) parent->child[j+1]=parent->child[j];
    parent->child[i+1]=z;
    for(int j=parent->n-1;j>=i;j--) { parent->keys[j+1]=parent->keys[j]; parent->vals[j+1]=parent->vals[j]; }
    parent->keys[i]=y->keys[31];
    parent->vals[i]=y->vals[31];
    parent->n++;
}
static void bt_insert_nonfull(btnode_t *x, long key,long val){
    int i=x->n-1;
    if(x->leaf){
        while(i>=0 && key < x->keys[i]){ x->keys[i+1]=x->keys[i]; x->vals[i+1]=x->vals[i]; i--; }
        x->keys[i+1]=key; x->vals[i+1]=val; x->n++;
    } else {
        while(i>=0 && key < x->keys[i]) i--;
        i++;
        if(x->child[i]->n==63){ bt_split(x,i,x->child[i]); if(key > x->keys[i]) i++; }
        bt_insert_nonfull(x->child[i],key,val);
    }
}
static void bt_insert(btree_t *t,long key,long val){
    if(!t->root){ t->root=calloc(1,sizeof(btnode_t)); t->root->leaf=1; t->root->n=0; }
    btnode_t *r=t->root;
    if(r->n==63){
        btnode_t *s=calloc(1,sizeof(btnode_t));
        s->leaf=0; s->n=0; s->child[0]=r;
        t->root=s;
        bt_split(s,0,r);
        bt_insert_nonfull(s,key,val);
    } else bt_insert_nonfull(r,key,val);
}
static long bt_search(btnode_t *x,long key){
    if(!x) return -1;
    int i=0;
    while(i < (int)x->n && key > x->keys[i]) i++;
    if(i < (int)x->n && key==x->keys[i]) return x->vals[i];
    if(x->leaf) return -1;
    return bt_search(x->child[i],key);
}

/* WAL */
static void wal_append(db_t *db,const char *line){
    char p[2048];
    snprintf(p,sizeof p,"%s/wal.log",db->dir);
    FILE *f=fopen(p,"a");
    if(f){ fputs(line,f); fputc('\n',f); fclose(f);}
}

/* Query handling */
static void trim(char *s){ /* trim leading/trailing spaces */ size_t i=0; while(s[i]==' ') i++; if(i) memmove(s,s+i,strlen(s+i)+1); size_t l=strlen(s); while(l>0 && (s[l-1]==' '||s[l-1]=='\n'||s[l-1]=='\r')) s[--l]=0; }

static void query_create_node(db_t *db,const char *q){
    /* CREATE NODE label name=value ... */
    char label[64]={0};
    /* find label after NODE */
    const char *p=strstr(q,"NODE");
    if(!p) p=strstr(q,"node");
    if(p){ p+=4; while(*p==' ') p++; sscanf(p,"%63s",label); }
    /* props: rest */
    node_t n; memset(&n,0,sizeof n);
    n.id=db->nextNodeId++;
    strncpy(n.label,label,sizeof n.label-1);
    /* props string: everything after label */
    const char *r=p+strlen(label);
    while(*r==' ') r++;
    strncpy(n.props,r,sizeof n.props-1);
    /* strip trailing */
    trim(n.props);
    if(db->nnode==db->cnode){ db->cnode*=2; db->nodes=realloc(db->nodes,db->cnode*sizeof(node_t));}
    db->nodes[db->nnode++]=n;
    btree_t *bt=bt_new(); /* not persisted fully; just use for lookup demo */
    (void)bt;
    char w[256]; snprintf(w,sizeof w,"CREATE NODE %ld %s",n.id,n.label);
    wal_append(db,w);
    db_save(db);
    printf("created node %ld (%s)\n",n.id,n.label);
}

static void query_create_edge(db_t *db,const char *q){
    /* CREATE EDGE src dst type */
    long src=0,dst=0; char type[64]={0};
    /* parse numbers */
    const char *p=strstr(q,"EDGE");
    if(!p) p=strstr(q,"edge");
    if(p){
        p+=4;
        sscanf(p,"%ld %ld %63s",&src,&dst,type);
    }
    edge_t e; memset(&e,0,sizeof e);
    e.id=db->nextEdgeId++;
    e.src=src; e.dst=dst; strncpy(e.type,type,sizeof e.type-1);
    if(db->nedge==db->cedge){ db->cedge*=2; db->edges=realloc(db->edges,db->cedge*sizeof(edge_t));}
    db->edges[db->nedge++]=e;
    wal_append(db,"CREATE EDGE");
    db_save(db);
    printf("created edge %ld %ld->%ld (%s)\n",e.id,src,dst,type);
}

static void query_match(db_t *db,const char *q){
    /* MATCH (a:Label) RETURN a  or MATCH (a)-[:TYPE]->(b) RETURN ... */
    if(strstr(q,"->")){
        /* traverse edges of type */
        char type[64]={0};
        const char *p=strstr(q,":");
        if(p){ p++; sscanf(p,"%63[^]]",type); }
        printf("edges type %s:\n",type);
        for(size_t i=0;i<db->nedge;i++){
            if(type[0]==0 || strcmp(db->edges[i].type,type)==0){
                printf("%ld: %ld -> %ld (%s)\n",db->edges[i].id,db->edges[i].src,db->edges[i].dst,db->edges[i].type);
            }
        }
    } else {
        /* nodes by label optional */
        char label[64]={0};
        const char *p=strstr(q,":");
        if(p){ p++; sscanf(p,"%63[^)]",label); }
        for(size_t i=0;i<db->nnode;i++){
            if(label[0]==0 || strcmp(db->nodes[i].label,label)==0){
                printf("node %ld %s %s\n",db->nodes[i].id,db->nodes[i].label,db->nodes[i].props);
            }
        }
    }
}

static void query_traverse(db_t *db,const char *q){
    /* TRAVERSE <id> <depth> */
    long start=0; int depth=1;
    const char *p=strstr(q,"TRAVERSE");
    if(!p) p=strstr(q,"traverse");
    if(p){ p+=8; sscanf(p,"%ld %d",&start,&depth); }
    printf("traversal from %ld depth %d:\n",start,depth);
    /* BFS */
    long *frontier=malloc(sizeof(long)*MAXNODES);
    size_t nf=0, fcap=MAXNODES;
    frontier[nf++]=start;
    int *visited=calloc(MAXNODES+1,sizeof(int));
    visited[start]=1;
    for(int d=0; d<depth && nf>0; d++){
        size_t nnext=0;
        long *next=malloc(sizeof(long)*MAXNODES);
        for(size_t i=0;i<nf;i++){
            long u=frontier[i];
            /* print node */
            for(size_t j=0;j<db->nnode;j++) if(db->nodes[j].id==u) printf("  node %ld %s\n",u,db->nodes[j].label);
            for(size_t e=0;e<db->nedge;e++){
                if(db->edges[e].src==u && !visited[db->edges[e].dst]){
                    visited[db->edges[e].dst]=1;
                    next[nnext++]=db->edges[e].dst;
                }
            }
        }
        free(frontier);
        frontier=next; nf=nnext;
    }
    free(frontier); free(visited);
}

int graphdb_run_query(const char *dir,const char *query){
    db_t *db=db_open(dir);
    char q[4096]; strncpy(q,query,sizeof q-1);
    trim(q);
    if(strncasecmp(q,"CREATE",6)==0){
        if(strcasestr(q,"EDGE")) query_create_edge(db,q);
        else query_create_node(db,q);
    } else if(strncasecmp(q,"MATCH",5)==0){
        query_match(db,q);
    } else if(strncasecmp(q,"TRAVERSE",8)==0){
        query_traverse(db,q);
    } else if(strncasecmp(q,"DUMP",4)==0){
        for(size_t i=0;i<db->nnode;i++) printf("node %ld %s %s\n",db->nodes[i].id,db->nodes[i].label,db->nodes[i].props);
        for(size_t i=0;i<db->nedge;i++) printf("edge %ld %ld->%ld %s\n",db->edges[i].id,db->edges[i].src,db->edges[i].dst,db->edges[i].type);
    } else {
        fprintf(stderr,"unknown query\n");
    }
    db_save(db);
    /* free */
    free(db->nodes); free(db->edges); free(db);
    return 0;
}

int graphdb_dump(const char *dir){
    return graphdb_run_query(dir,"DUMP");
}
