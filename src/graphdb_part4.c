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