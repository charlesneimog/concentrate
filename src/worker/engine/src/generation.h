#pragma once

static void assistant_turn(int start,int stop){
    emit(stop);
    encode("\n");
    emit(start);
    encode("assistant\n");
    emit(special("<think>"));
    encode("\n\n");
    emit(special("</think>"));
    encode("\n\n");
}

static int prompt(const char *question,int start,int stop) {
    emit(start);
    encode("user\n");
    encode(question);
    int user_end=count;
    assistant_turn(start,stop);
    return user_end;
}

static void debug_prompt(void) {
    if (!enabled("QWEN_DEBUG_CONTEXT")) return;
    fputs("[context] FINAL PROMPT BEGIN\n", stderr);
    for (int i = 0; i < count; i++) write_token(stderr, ids[i]);
    fputs("\n[context] FINAL PROMPT END\n", stderr);
}

static int infer(FILE *out,long limit,int batch,int start,int stop,int eot,
                 const char *state_path,int boundary,int exact,double start_time) {
    if (count+limit>context_capacity) limit=context_capacity-count;
    fprintf(stderr,"%zu tensores, %d tokens de entrada, limite de %ld tokens de saida\n",nt,count,limit);
    int next=-1;
    int warm=!interactive && enabled("QWEN_WARM");
    for (int repeat=0;repeat<=warm;repeat++) {
        int first=next;
        if (repeat) {
            reset_sequence();
            start_time=omp_get_wtime();
        }
        unsigned hit=interactive?(unsigned)boundary:state_path?prepare_prefix(state_path,boundary,batch,exact):0;
        int begin=interactive?boundary:state_path?(hit?(int)hit:boundary):0;
        for (int pos=begin;pos<count;pos+=batch) {
            int n=count-pos<batch?count-pos:batch;
            fprintf(stderr,"\rPrompt %d/%d",pos+n,count);
            next=graph_forward(ids+pos,n,pos,pos+n==count);
        }
        fputc('\n',stderr);
        if (repeat && first!=next) fail("warm prefill changed the first token");
        double prefill=omp_get_wtime()-start_time;
        fprintf(stderr,"Prefill %s: %.3f s, %.2f tok/s | leituras=%llu escritas=%llu\n",
                interactive?"sessao":repeat?"quente":"com upload",prefill,(count-hit)/prefill,reads,writes);
        report(repeat?"PREFILL QUENTE":"PREFILL",count-hit,prefill);
        prof=(Profile){0};
        fprintf(stderr,"Prefill: %u gravacoes, %u reusos\n",recordings,replays);
        reads=writes=recordings=replays=0;
    }
    cache_counters_reset();
    double decode=0;
    int steps=0;
    int complete=0;
    for(int i=0;i<limit;i++){
        if(next==stop || next==eot || next==start){complete=1;break;}
        write_token(out,next);
        if(i+1<limit){
            double t=omp_get_wtime();
            next=graph_forward(&next,1,count+i,1);
            decode+=omp_get_wtime()-t;
            steps++;
        }
    }
    cache_counters_report();
    if(out!=stdout) {
        if(steps)fprintf(stderr,"Decode: %d passos, %.3f s, %.3f tok/s\n",steps,decode,steps/decode);
        return complete;
    }
    putchar('\n');
    if (steps) fprintf(stderr,"Decode: %d passos, %.3f s, %.3f tok/s | %.1f leituras e %.1f escritas por passo\n",
        steps,decode,steps/decode,(double)reads/steps,(double)writes/steps);
    fprintf(stderr,"Decode Vulkan: %u gravacoes, %u reusos\n",recordings,replays);
    if (profiling && steps) {
        report("DECODE",steps,decode);
        if (!interactive) stream_test();
    }
    return complete;
}

static int batch_size(void) {
    char *end;
    int batch=DEFAULT_BATCH;
    const char *env=getenv("QWEN_BATCH");
    if (env) {
        long b=strtol(env,&end,10);
        if (*end || b<1 || b>MAX_BATCH) fail("QWEN_BATCH: 1..1024");
        batch=b;
    }
    return batch;
}
