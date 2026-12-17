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
