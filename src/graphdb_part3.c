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
