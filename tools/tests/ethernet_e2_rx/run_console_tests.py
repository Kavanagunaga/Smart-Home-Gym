#!/usr/bin/env python3
"""Compile the E2 console itself with UART register readiness emulated on host."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[2]
HEADER='''#include <stdint.h>
typedef struct { volatile uint32_t TDR; } Registers;
typedef struct { Registers *Instance; } UART_HandleTypeDef;
#define RESET 0
#define UART_FLAG_TXE 1
int uart_ready(void);
#define __HAL_UART_GET_FLAG(h,f) uart_ready()
'''
FIXTURE=r'''
#include "main.h"
#include "eth_e2_console.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>
int _write(int,char *,int);
static Registers regs={.TDR=0x10000};
UART_HandleTypeDef hlpuart1={.Instance=&regs};
static char output[20000];static unsigned used,checks;static bool ready;
static void harvest(void) {if(regs.TDR!=0x10000){output[used++]=(char)regs.TDR;regs.TDR=0x10000;}}
int uart_ready(void) {++checks;harvest();return ready;}
int __io_putchar(int c) {harvest();output[used++]=(char)c;return c;}
int main(int argc,char **argv) {
    assert(argc==2);
    assert(_write(1,"PRE",3)==3 && used==3);eth_e2_console_defer();
    if(!strcmp(argv[1],"uart_not_ready")) {
        assert(_write(1,"QUEUED",6)==6 && used==3);
        eth_e2_console_poll();assert(checks==1 && used==3);
        eth_e2_console_stop();assert(used==9 && !memcmp(output,"PREQUEUED",9));return 0;
    }
    ready=true;
    if(!strcmp(argv[1],"bounded_poll")) {
        char text[100];memset(text,'x',sizeof text);assert(_write(1,text,100)==100);
        eth_e2_console_poll();harvest();assert(checks==16 && used==19);
        eth_e2_console_stop();assert(used==103 && !eth_e2_console_failed());return 0;
    }
    if(!strcmp(argv[1],"queue_wrap_order")) {
        ready=true;
        char text[100];for(unsigned i=0;i<100;++i)text[i]=(char)('A'+i%26);
        for(unsigned block=0;block<100;++block) {
            assert(_write(1,text,100)==100);
            for(unsigned i=0;i<7;++i)eth_e2_console_poll();
        }
        eth_e2_console_stop();harvest();assert(used==10003 && !eth_e2_console_failed());
        for(unsigned block=0;block<100;++block)assert(!memcmp(output+3+100*block,text,100));
        return 0;
    }
    assert(!strcmp(argv[1],"overflow_is_failure"));
    char text[4096];memset(text,'z',sizeof text);
    assert(_write(1,text,4096)==4096 && _write(1,"EXCESS",6)==-1 && eth_e2_console_failed());
    eth_e2_console_stop();assert(used==4099 && !memcmp(output+3,text,4096));return 0;
}
'''

def main():
    with tempfile.TemporaryDirectory(prefix='e2-console-test-') as directory:
        temp=Path(directory)
        (temp/'main.h').write_text(HEADER)
        (temp/'test.c').write_text(FIXTURE)
        subprocess.run(['gcc','-std=c11','-O1','-g','-Wall','-Wextra','-Werror',
                        '-fsanitize=address,undefined','-fno-sanitize-recover=all','-fno-pie','-no-pie',
                        '-I'+directory,'-I'+str(ROOT/'platform/FSBL/eth_e2/Inc'),
                        str(temp/'test.c'),str(ROOT/'platform/FSBL/eth_e2/Src/eth_e2_console.c'),
                        '-o',str(temp/'test')],check=True)
        env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0:halt_on_error=1')
        for case in ['uart_not_ready','bounded_poll','queue_wrap_order','overflow_is_failure']:
            subprocess.run([str(temp/'test'),case],check=True,env=env,timeout=5)
            print('PASS '+case)

if __name__=='__main__':main()
