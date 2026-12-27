#include <stdio.h>
#include <stdlib.h>
#include "expert_cache.h"

#define CHECK(x) do { if(!(x)){fprintf(stderr,"cache test line %d: %s\n",__LINE__,#x);return 1;} } while(0)

int main(void){
    uint64_t sizes[40][3],staging[3]={66ull<<20,66ull<<20,136ull<<20};
    ExpertCacheLayout layout;
    for(int i=0;i<40;i++){
        sizes[i][0]=sizes[i][1]=66ull<<20;
        sizes[i][2]=(i%3==0?136ull:98ull)<<20;
    }
    for(int l=0;l<40;l++){
        unsigned cap=expert_cache_layout(&layout,l,sizes,staging,4096,0,144ull<<20);
        if(40-l>32){CHECK(!cap);continue;}
        CHECK(cap>=8);
        for(int k=0;k<3;k++){
            uint64_t end=0;
            for(int i=l;i<40;i++){
                uint64_t off=layout.offset[i][k];
                CHECK(off>=end && off%4096==0);
                end=off+sizes[i][k]/256*cap;
                CHECK(end<=staging[k]);
            }
        }
    }
    CHECK(!expert_cache_layout(&layout,40,sizes,staging,4096,0,144ull<<20));

    // Mixed formats constrain the three staging buffers differently.
    uint64_t grown[3];
    memcpy(grown,staging,sizeof grown);
    unsigned larger=expert_cache_layout(&layout,34,sizes,grown,4096,80ull<<20,144ull<<20);
    CHECK(larger>256/6);
    uint64_t extra=0;
    for(int k=0;k<3;k++){
        CHECK(grown[k]>=staging[k] && grown[k]<=(144ull<<20));
        extra+=grown[k]-staging[k];
        uint64_t end=0;
        for(int i=34;i<40;i++){
            uint64_t off=layout.offset[i][k];
            CHECK(off>=end && off%4096==0);
            end=off+sizes[i][k]/256*larger;
            CHECK(end<=grown[k]);
        }
    }
    CHECK(extra>0 && extra<=(80ull<<20));
    ExpertCache c={0};
    unsigned ids[8]={0,1,2,3,4,5,6,7},slots[8];
    unsigned char misses[8];
    CHECK(expert_cache_select(&c,8,ids,slots,misses)==8);
    CHECK(expert_cache_select(&c,8,ids,slots,misses)==0);
    unsigned next[8]={8,9,10,11,0,1,2,3};
    CHECK(expert_cache_select(&c,8,next,slots,misses)==4);
    for(int k=0;k<8;k++){
        CHECK(c.entry[slots[k]].expert==next[k]);
        CHECK(misses[k]==(k<4));
    }
    CHECK(expert_cache_select(&c,8,next,slots,misses)==0);
    memset(&c,0,sizeof c);
    CHECK(expert_cache_select(&c,8,next,slots,misses)==8);

    // Force evictions on thousands of deterministic top-k sets. Verify each
    // returned slot, unique selection and hit/miss counts against prior state.
    memset(&c,0,sizeof c);
    unsigned seed=1;
    for(int round=0;round<10000;round++){
        unsigned char selected[256]={0};
        for(int k=0;k<8;k++){
            unsigned id;
            do{seed=1664525u*seed+1013904223u;id=(seed>>16)&255;}while(selected[id]);
            selected[id]=1;ids[k]=id;
        }
        int expected=0;
        for(int k=0;k<8;k++){
            int hit=0;
            for(int j=0;j<51;j++)hit|=c.entry[j].valid && c.entry[j].expert==ids[k];
            expected+=!hit;
        }
        CHECK(expert_cache_select(&c,51,ids,slots,misses)==expected);
        for(int k=0;k<8;k++){
            CHECK(slots[k]<51 && c.entry[slots[k]].valid && c.entry[slots[k]].expert==ids[k]);
            for(int j=0;j<k;j++)CHECK(slots[k]!=slots[j]);
        }
    }
    unsigned duplicate[8]={1,1,1,1,1,1,1,1};
    memset(&c,0,sizeof c);
    CHECK(expert_cache_select(&c,8,duplicate,slots,misses)==1);
    for(int k=1;k<8;k++)CHECK(slots[k]==slots[0]);
    CHECK(expert_cache_select(&c,7,ids,slots,misses)==-1);
    ids[0]=256;
    CHECK(expert_cache_select(&c,51,ids,slots,misses)==-1);
    puts("Expert cache partition, hit/miss, pinned eviction and invalidation OK");
    return 0;
}
